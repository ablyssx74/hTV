// hTV on Vitruvian. Its SDL has no video driver for app_server, so SDL's window is kept offscreen (it holds the OpenGL
// context and the event queue) and the picture is shown in a BWindow. The window's input, dropped files and files opened
// from Tracker are queued as the SDL events hTV already handles. SDL does not make a BApplication there, so this does.
// Included after <SDL2/SDL.h>. The same way of working as HaikuSuperMusicThingy's port.
#pragma once

#include <Application.h>
#include <Bitmap.h>
#include <Entry.h>
#include <Path.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>
#include <OS.h>
#include <atomic>
#include <cstdlib>
#include <cstring>

namespace htv_vos {

inline std::atomic<int> gWidth{740}, gHeight{520};
inline std::atomic<bool> gFullscreen{false};
inline std::atomic<bool> gEnding{false};   // the main loop is done: the application may quit

inline void PushKey(SDL_Keycode key)
{
	SDL_Event e = {};
	e.type = SDL_KEYDOWN;
	e.key.keysym.sym = key;
	SDL_PushEvent(&e);
}

inline void PushRedraw()
{
	SDL_Event e = {};
	e.type = SDL_WINDOWEVENT;
	e.window.event = SDL_WINDOWEVENT_RESIZED;
	SDL_PushEvent(&e);
}

inline void PushQuit()
{
	SDL_Event e = {};
	e.type = SDL_QUIT;
	SDL_PushEvent(&e);
}

// the first file of a drop or an "open with" (hTV plays one at a time)
inline void PushFiles(const BMessage* message)
{
	entry_ref ref;
	if (message->FindRef("refs", &ref) != B_OK)
		return;
	BEntry entry(&ref, true);
	BPath path;
	if (entry.GetPath(&path) != B_OK)
		return;
	SDL_Event e = {};
	e.type = SDL_DROPFILE;
	e.drop.file = SDL_strdup(path.Path());
	SDL_PushEvent(&e);
}

class App : public BApplication {
public:
	App(sem_id ready) : BApplication("application/x-vnd.hTV"), fReady(ready) {}
	void ReadyToRun() override { release_sem(fReady); }
	void RefsReceived(BMessage* message) override { PushFiles(message); }
	bool QuitRequested() override
	{
		if (gEnding)
			return true;
		PushQuit();   // the main loop ends the program
		return false;
	}
private:
	sem_id fReady;
};

class VideoView : public BView {
public:
	VideoView(BRect frame) : BView(frame, "video", B_FOLLOW_ALL, B_WILL_DRAW | B_FRAME_EVENTS)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}
	void AttachedToWindow() override { MakeFocus(true); }
	void Draw(BRect) override
	{
		SetHighColor(0, 0, 0);
		if (bitmap == nullptr)
			FillRect(Bounds());
		else
			DrawBitmap(bitmap, B_ORIGIN);
	}
	void FrameResized(float width, float height) override
	{
		gWidth = (int)width + 1;
		gHeight = (int)height + 1;
		PushRedraw();
	}
	void KeyDown(const char* bytes, int32 count) override
	{
		if (count < 1)
			return;
		switch (bytes[0]) {
			case B_UP_ARROW: PushKey(SDLK_UP); break;
			case B_DOWN_ARROW: PushKey(SDLK_DOWN); break;
			case B_LEFT_ARROW: PushKey(SDLK_LEFT); break;
			case B_RIGHT_ARROW: PushKey(SDLK_RIGHT); break;
			default:
				// SDL's key codes of printing keys are their lower case characters
				PushKey((bytes[0] >= 'A' && bytes[0] <= 'Z') ? bytes[0] - 'A' + 'a' : bytes[0]);
				break;
		}
	}
	void MouseDown(BPoint where) override
	{
		MakeFocus(true);
		BMessage* message = Window()->CurrentMessage();
		int32 buttons = message->GetInt32("buttons", 0);
		SDL_Event e = {};
		e.type = SDL_MOUSEBUTTONDOWN;
		e.button.button = (buttons & B_SECONDARY_MOUSE_BUTTON) ? SDL_BUTTON_RIGHT
			: (buttons & B_TERTIARY_MOUSE_BUTTON) ? SDL_BUTTON_MIDDLE : SDL_BUTTON_LEFT;
		e.button.clicks = message->GetInt32("clicks", 1);
		e.button.x = (int)where.x;
		e.button.y = (int)where.y;
		SDL_PushEvent(&e);
	}
	void MessageReceived(BMessage* message) override
	{
		if (message->what == B_SIMPLE_DATA && message->HasRef("refs")) {
			PushFiles(message);
			return;
		}
		if (message->what != B_MOUSE_WHEEL_CHANGED) {
			BView::MessageReceived(message);
			return;
		}
		float delta = message->GetFloat("be:wheel_delta_y", 0);
		if (delta == 0)
			return;
		SDL_Event e = {};
		e.type = SDL_MOUSEWHEEL;
		e.wheel.y = delta < 0 ? 1 : -1;
		SDL_PushEvent(&e);
	}
	BBitmap* bitmap = nullptr;   // the picture on show; changed with the window locked
};

class VideoWindow : public BWindow {
public:
	VideoWindow(BRect frame, const char* title) : BWindow(frame, title, B_TITLED_WINDOW, 0)
	{
		view = new VideoView(Bounds());
		AddChild(view);
	}
	~VideoWindow() override { delete view->bitmap; }
	bool QuitRequested() override
	{
		PushQuit();
		return false;
	}
	VideoView* view;
	BRect restore;
};

inline VideoWindow* gWindow = nullptr;
inline thread_id gAppThread = -1;

inline int32 AppThread(void* data)
{
	App* app = new App((sem_id)(addr_t)data);
	app->Run();
	delete app;
	return 0;
}

inline int Init(Uint32 flags)
{
	setenv("SDL_VIDEODRIVER", "offscreen", 1);
	// (leave Ctrl-C and kill their usual effect)
	SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
	int result = SDL_Init(flags);
	if (result != 0)
		return result;
	sem_id ready = create_sem(0, "hTV application ready");
	gAppThread = spawn_thread(AppThread, "hTV application", B_NORMAL_PRIORITY, (void*)(addr_t)ready);
	resume_thread(gAppThread);
	acquire_sem(ready);
	delete_sem(ready);
	return 0;
}

inline void Quit()
{
	if (be_app != nullptr && gAppThread >= 0) {
		// (the application ends its own loop: Quit() from another thread leaves Run() waiting there)
		gEnding = true;
		be_app->PostMessage(B_QUIT_REQUESTED);
		status_t status;
		wait_for_thread(gAppThread, &status);
	}
	SDL_Quit();
}

inline SDL_Window* CreateWindow(const char* title, int, int, int w, int h, Uint32 flags)
{
	BRect screen = BScreen().Frame();
	// (the offscreen buffer cannot be resized, so it is as large as the screen and only the window's part of it is drawn)
	SDL_Window* sdl = SDL_CreateWindow(title, 0, 0, (int)screen.Width() + 1, (int)screen.Height() + 1, flags);
	if (sdl == nullptr)
		return nullptr;
	float left = (int)((screen.Width() - w) / 2), top = (int)((screen.Height() - h) / 2);
	gWindow = new VideoWindow(BRect(left, top, left + w - 1, top + h - 1), title);
	gWidth = w;
	gHeight = h;
	gWindow->Show();
	return sdl;
}

inline void DestroyWindow(SDL_Window* sdl)
{
	if (gWindow != nullptr && gWindow->Lock())
		gWindow->Quit();
	gWindow = nullptr;
	SDL_DestroyWindow(sdl);
}

inline void SetWindowTitle(SDL_Window*, const char* title)
{
	if (gWindow != nullptr && gWindow->Lock()) {
		gWindow->SetTitle(title);
		gWindow->Unlock();
	}
}

// (the window on screen is ours, so SDL's minimum for its hidden one would do nothing)
inline void SetWindowMinimumSize(SDL_Window*, int w, int h)
{
	if (gWindow != nullptr && gWindow->Lock()) {
		gWindow->SetSizeLimits(w - 1, 32767, h - 1, 32767);
		gWindow->Unlock();
	}
}

inline void RaiseWindow(SDL_Window*)
{
	if (gWindow != nullptr)
		gWindow->Activate();
}

inline void GetWindowSize(SDL_Window*, int* w, int* h)
{
	*w = gWidth;
	*h = gHeight;
}

// where the picture is on the screen
inline void GetWindowPosition(SDL_Window*, int* x, int* y)
{
	BPoint origin(0, 0);
	if (gWindow != nullptr && gWindow->Lock()) {
		gWindow->view->ConvertToScreen(&origin);
		gWindow->Unlock();
	}
	*x = (int)origin.x;
	*y = (int)origin.y;
}

inline int SetWindowFullscreen(SDL_Window*, Uint32 flags)
{
	if (gWindow == nullptr || !gWindow->Lock())
		return -1;
	BRect target;
	if (flags != 0 && !gFullscreen) {
		gWindow->restore = gWindow->Frame();
		target = BScreen(gWindow).Frame();
		gWindow->SetLook(B_NO_BORDER_WINDOW_LOOK);
		gWindow->SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
		gFullscreen = true;
	} else if (flags == 0 && gFullscreen) {
		target = gWindow->restore;
		gWindow->SetFeel(B_NORMAL_WINDOW_FEEL);
		gWindow->SetLook(B_TITLED_WINDOW_LOOK);
		gFullscreen = false;
	}
	if (target.IsValid()) {
		gWindow->MoveTo(target.LeftTop());
		gWindow->ResizeTo(target.Width(), target.Height());
		gWidth = (int)target.Width() + 1;    // (the next frame is asked for at once)
		gHeight = (int)target.Height() + 1;
		gWindow->Activate();
		gWindow->view->MakeFocus(true);
	}
	gWindow->Unlock();
	PushRedraw();
	return 0;
}

inline int ShowCursor(int toggle)
{
	if (be_app == nullptr)
		return toggle;
	if (toggle == SDL_DISABLE)
		be_app->HideCursor();
	else
		be_app->ShowCursor();
	return toggle;
}

// a bitmap of the picture's size; the window draws it, so it is replaced with the window locked
inline BBitmap* Bitmap(int w, int h)
{
	static BBitmap* bitmap = nullptr;
	if (bitmap == nullptr || (int)bitmap->Bounds().Width() + 1 != w || (int)bitmap->Bounds().Height() + 1 != h) {
		if (gWindow == nullptr || !gWindow->Lock())
			return nullptr;
		delete gWindow->view->bitmap;
		bitmap = gWindow->view->bitmap = new BBitmap(BRect(0, 0, w - 1, h - 1), B_RGB32);
		memset(bitmap->Bits(), 0, bitmap->BitsLength());
		gWindow->Unlock();
	}
	return bitmap;
}

inline void Present()
{
	if (gWindow != nullptr && gWindow->LockWithTimeout(100000) == B_OK) {
		if (gWindow->view->bitmap != nullptr)
			gWindow->view->DrawBitmap(gWindow->view->bitmap, B_ORIGIN);
		gWindow->view->Sync();
		gWindow->Unlock();
	}
}

// OpenGL: mpv is asked to draw with its rows from the top (no flip), so they are read straight into the bitmap
inline void SwapWindow(SDL_Window*)
{
	const int w = gWidth, h = gHeight;
	BBitmap* bitmap = Bitmap(w, h);
	if (bitmap == nullptr || bitmap->BytesPerRow() != w * 4)
		return;
	glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, bitmap->Bits());
	Present();
}

// Without OpenGL (HTV_RENDER=sw): hTV's "texture" is the bitmap itself
inline SDL_Renderer* CreateRenderer(SDL_Window*, int, Uint32)
{
	static int renderer;
	return (SDL_Renderer*)&renderer;
}
inline SDL_Texture* CreateTexture(SDL_Renderer*, Uint32, int, int w, int h) { return (SDL_Texture*)Bitmap(w, h); }
inline void DestroyTexture(SDL_Texture*) {}
inline void DestroyRenderer(SDL_Renderer*) {}
inline int LockTexture(SDL_Texture* texture, const SDL_Rect*, void** pixels, int* pitch)
{
	BBitmap* bitmap = (BBitmap*)texture;
	if (bitmap == nullptr)
		return -1;
	*pixels = bitmap->Bits();
	*pitch = bitmap->BytesPerRow();
	return 0;
}
inline void UnlockTexture(SDL_Texture*) {}
inline int RenderClear(SDL_Renderer*) { return 0; }
inline int RenderCopy(SDL_Renderer*, SDL_Texture*, const SDL_Rect*, const SDL_Rect*) { return 0; }
inline void RenderPresent(SDL_Renderer*) { Present(); }

}   // namespace htv_vos

#define SDL_Init                htv_vos::Init
#define SDL_Quit                htv_vos::Quit
#define SDL_CreateWindow        htv_vos::CreateWindow
#define SDL_DestroyWindow       htv_vos::DestroyWindow
#define SDL_SetWindowTitle      htv_vos::SetWindowTitle
#define SDL_SetWindowMinimumSize htv_vos::SetWindowMinimumSize
#define SDL_RaiseWindow         htv_vos::RaiseWindow
#define SDL_GetWindowSize       htv_vos::GetWindowSize
#define SDL_GetWindowPosition   htv_vos::GetWindowPosition
#define SDL_SetWindowFullscreen htv_vos::SetWindowFullscreen
#define SDL_ShowCursor          htv_vos::ShowCursor
#define SDL_GL_SwapWindow       htv_vos::SwapWindow
#define SDL_CreateRenderer      htv_vos::CreateRenderer
#define SDL_DestroyRenderer     htv_vos::DestroyRenderer
#define SDL_CreateTexture       htv_vos::CreateTexture
#define SDL_DestroyTexture      htv_vos::DestroyTexture
#define SDL_LockTexture         htv_vos::LockTexture
#define SDL_UnlockTexture       htv_vos::UnlockTexture
#define SDL_RenderClear         htv_vos::RenderClear
#define SDL_RenderCopy          htv_vos::RenderCopy
#define SDL_RenderPresent       htv_vos::RenderPresent
