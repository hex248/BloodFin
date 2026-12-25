#include "desktop.h"
#include "os.h"
#include "queue.h"

#include <initguid.h>
#include <roapi.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemmediatransportcontrolsinterop.h>
#include <wincred.h>
#include <windows.media.h>
#include <winstring.h>

// credential manager. it answers at once, so there is nothing to wait for on the way out.

static wchar_t *widen(const char *text) {
    int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    wchar_t *wide = n > 0 ? malloc((size_t)n * sizeof(*wide)) : NULL;
    if (wide) MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, n);
    return wide;
}

static wchar_t *entry_for(const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len) {
    char *server_text = bf_dup(server, server_len), *user_text = bf_dup(user, user_len);
    char name[512];
    int n = server_text && user_text ? snprintf(name, sizeof(name), "BloodFin/%s/%s", server_text, user_text) : -1;
    free(server_text);
    free(user_text);
    return n > 0 && (size_t)n < sizeof(name) ? widen(name) : NULL;
}

void bf_secret_lookup(uint32_t id, const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len) {
    wchar_t *name = entry_for(server, server_len, user, user_len);
    PCREDENTIALW found = NULL;
    if (name && CredReadW(name, CRED_TYPE_GENERIC, 0, &found)) {
        bf_queue_push_copy(BF_EVENT_SECRET, id, 1, found->CredentialBlob, found->CredentialBlobSize);
        bf_wipe(found->CredentialBlob, found->CredentialBlobSize);
        CredFree(found);
    } else {
        bf_queue_push_copy(BF_EVENT_SECRET, id, name && GetLastError() == ERROR_NOT_FOUND ? 0 : -1, NULL, 0);
    }
    free(name);
}

void bf_secret_store(uint32_t id, const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len,
                     const uint8_t *token, size_t token_len) {
    wchar_t *name = entry_for(server, server_len, user, user_len);
    CREDENTIALW entry = {
        .Type = CRED_TYPE_GENERIC, .TargetName = name, .CredentialBlobSize = (DWORD)token_len, .CredentialBlob = (LPBYTE)token,
        .Persist = CRED_PERSIST_LOCAL_MACHINE, .UserName = L"BloodFin",
    };
    bf_queue_push_copy(BF_EVENT_SECRET, id, name && CredWriteW(&entry, 0) ? 1 : -1, NULL, 0);
    free(name);
}

void bf_secret_clear(const uint8_t *server, size_t server_len, const uint8_t *user, size_t user_len) {
    wchar_t *name = entry_for(server, server_len, user, user_len);
    if (name) CredDeleteW(name, CRED_TYPE_GENERIC, 0);
    free(name);
}

void bf_desktop_stop(void) {}

// media keys, through the system media transport controls. used from the ui thread only.

typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControls               Controls;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsDisplayUpdater Updater;
typedef __x_ABI_CWindows_CMedia_CIMusicDisplayProperties                     MusicText;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsButtonPressedEventArgs PressedArgs;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs     Handler;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgsVtbl HandlerVtbl;

// the sdk's headers declare these but no library holds them.
static const IID INTEROP_ID = { 0xddb0472d, 0xc911, 0x4a1f, { 0x86, 0xd9, 0xdc, 0x3d, 0x71, 0xa9, 0x5f, 0x5a } };
static const IID CONTROLS_ID = { 0x99fa3ff4, 0x1742, 0x42a6, { 0x90, 0x2e, 0x08, 0x7d, 0x41, 0xf9, 0x65, 0xec } };
static const IID PRESSED_HANDLER_ID = { 0x0557e996, 0x7b23, 0x5bae, { 0xaa, 0x81, 0xea, 0x0d, 0x67, 0x11, 0x43, 0xa4 } };

static Controls *g_controls;

static HRESULT STDMETHODCALLTYPE handler_query(Handler *self, REFIID iid, void **out) {
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IAgileObject)
        && !IsEqualIID(iid, &PRESSED_HANDLER_ID)) {
        *out = NULL;
        return E_NOINTERFACE;
    }
    *out = self;
    return S_OK;
}
// the one handler lives as long as the program.
static ULONG STDMETHODCALLTYPE handler_ref(Handler *self) { (void)self; return 1; }

static HRESULT STDMETHODCALLTYPE handler_invoke(Handler *self, Controls *sender, PressedArgs *args) {
    (void)self; (void)sender;
    __x_ABI_CWindows_CMedia_CSystemMediaTransportControlsButton button;
    if (FAILED(args->lpVtbl->get_Button(args, &button))) return S_OK;
    uint32_t action = 0;
    switch (button) {
    case SystemMediaTransportControlsButton_Play:     action = BF_MEDIA_PLAY; break;
    case SystemMediaTransportControlsButton_Pause:    action = BF_MEDIA_PAUSE; break;
    case SystemMediaTransportControlsButton_Stop:     action = BF_MEDIA_STOP; break;
    case SystemMediaTransportControlsButton_Next:     action = BF_MEDIA_NEXT; break;
    case SystemMediaTransportControlsButton_Previous: action = BF_MEDIA_PREVIOUS; break;
    default: return S_OK;
    }
    bf_queue_push_copy(BF_EVENT_MEDIA, action, 0, NULL, 0);
    return S_OK;
}

static HandlerVtbl g_handler_calls = { handler_query, handler_ref, handler_ref, handler_invoke };
static Handler     g_handler = { &g_handler_calls };

static BOOL CALLBACK find_window(HWND window, LPARAM out) {
    DWORD process;
    GetWindowThreadProcessId(window, &process);
    if (process != GetCurrentProcessId() || !IsWindowVisible(window)) return TRUE;
    *(HWND *)out = window;
    return FALSE;
}

static Controls *controls(void) {
    if (g_controls) return g_controls;
    HWND window = NULL;
    EnumWindows(find_window, (LPARAM)&window);
    if (!window) return NULL;
    (void)RoInitialize(RO_INIT_SINGLETHREADED);
    HSTRING name;
    ISystemMediaTransportControlsInterop *interop = NULL;
    static const wchar_t class_name[] = L"Windows.Media.SystemMediaTransportControls";
    if (FAILED(WindowsCreateString(class_name, ARRAYSIZE(class_name) - 1, &name))) return NULL;
    HRESULT hr = RoGetActivationFactory(name, &INTEROP_ID, (void **)&interop);
    WindowsDeleteString(name);
    if (FAILED(hr)) return NULL;
    hr = interop->lpVtbl->GetForWindow(interop, window, &CONTROLS_ID, (void **)&g_controls);
    interop->lpVtbl->Release(interop);
    if (FAILED(hr)) return g_controls = NULL;
    EventRegistrationToken token;
    g_controls->lpVtbl->add_ButtonPressed(g_controls, &g_handler, &token);
    g_controls->lpVtbl->put_IsPlayEnabled(g_controls, TRUE);
    g_controls->lpVtbl->put_IsPauseEnabled(g_controls, TRUE);
    g_controls->lpVtbl->put_IsStopEnabled(g_controls, TRUE);
    return g_controls;
}

static HSTRING string_of(const uint8_t *text, size_t len) {
    char *copy = bf_dup(text, len);
    wchar_t *wide = copy ? widen(copy) : NULL;
    HSTRING out = NULL;
    if (wide) (void)WindowsCreateString(wide, (UINT32)wcslen(wide), &out);
    free(wide);
    free(copy);
    return out;
}

void bf_media_show(const uint8_t *title, size_t title_len, const uint8_t *subtitle, size_t subtitle_len,
                   const uint8_t *art_url, size_t art_len, uint64_t duration_ms, uint32_t flags) {
    (void)art_url; (void)art_len; (void)duration_ms;
    Controls *c = controls();
    if (!c) return;
    c->lpVtbl->put_IsEnabled(c, TRUE);
    c->lpVtbl->put_IsNextEnabled(c, (flags & BF_MEDIA_CAN_NEXT) != 0);
    c->lpVtbl->put_IsPreviousEnabled(c, (flags & BF_MEDIA_CAN_PREVIOUS) != 0);
    Updater *updater = NULL;
    if (FAILED(c->lpVtbl->get_DisplayUpdater(c, &updater))) return;
    MusicText *text = NULL;
    // the video kind has no field for the show's name that the panel displays.
    updater->lpVtbl->put_Type(updater, MediaPlaybackType_Music);
    if (SUCCEEDED(updater->lpVtbl->get_MusicProperties(updater, &text))) {
        HSTRING first = string_of(title, title_len), second = string_of(subtitle, subtitle_len);
        text->lpVtbl->put_Title(text, first);
        text->lpVtbl->put_Artist(text, second);
        WindowsDeleteString(first);
        WindowsDeleteString(second);
        text->lpVtbl->Release(text);
    }
    updater->lpVtbl->Update(updater);
    updater->lpVtbl->Release(updater);
}

void bf_media_progress(uint32_t playing, uint64_t position_ms, uint32_t volume, uint32_t seeked) {
    (void)position_ms; (void)volume; (void)seeked;
    if (g_controls) g_controls->lpVtbl->put_PlaybackStatus(g_controls, playing ? MediaPlaybackStatus_Playing : MediaPlaybackStatus_Paused);
}

void bf_media_hide(void) {
    if (!g_controls) return;
    g_controls->lpVtbl->put_PlaybackStatus(g_controls, MediaPlaybackStatus_Closed);
    g_controls->lpVtbl->put_IsEnabled(g_controls, FALSE);
}

// keeping the screen on. the request belongs to the thread that makes it, which is the ui's.
void bf_desktop_keep_awake(bool awake) {
    SetThreadExecutionState(awake ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
}

// the system draws the title bar here.
uint32_t bf_window_frame(uint64_t host) { (void)host; return BF_FRAME_SYSTEM; }
void     bf_window_action(uint64_t host, uint32_t action) { (void)host; (void)action; }

// places

static size_t narrow(const wchar_t *path, const char *more, uint8_t *out, size_t cap) {
    char text[4096];
    int n = WideCharToMultiByte(CP_UTF8, 0, path, -1, text, (int)(sizeof(text) - strlen(more)), NULL, NULL);
    if (n <= 0) return 0;
    strcpy(text + n - 1, more);
    for (char *c = text; *c; c++) if (*c == '\\') *c = '/';
    return bf_copy_out(text, out, cap);
}

size_t bf_place(uint32_t which, uint8_t *out, size_t cap) {
    if (which == BF_PLACE_ASSETS) {
        wchar_t path[2048];
        DWORD n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
        wchar_t *slash = n && n < ARRAYSIZE(path) ? wcsrchr(path, L'\\') : NULL;
        if (!slash) return 0;
        *slash = 0;
        return narrow(path, "/assets", out, cap);
    }
    PWSTR roaming = NULL;
    size_t len = 0;
    if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_RoamingAppData, 0, NULL, &roaming))) len = narrow(roaming, "/BloodFin", out, cap);
    CoTaskMemFree(roaming);
    return len;
}
