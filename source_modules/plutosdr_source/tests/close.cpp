// Close the test GUI via WM_DELETE_WINDOW on its private Xvfb display.
#include <X11/Xlib.h>
#include <cstring>

int main() {
    Display* d = XOpenDisplay(nullptr);
    if (!d) return 1;
    Window root, parent, *children;
    unsigned n;
    XQueryTree(d, DefaultRootWindow(d), &root, &parent, &children, &n);
    bool found = false;
    for (unsigned i = 0; i < n; ++i) {
        char* name = nullptr;
        if (!XFetchName(d, children[i], &name)) continue;
        if (name && strstr(name, "SDR++")) {
            XEvent event{};
            event.xclient.type = ClientMessage;
            event.xclient.window = children[i];
            event.xclient.message_type = XInternAtom(d, "WM_PROTOCOLS", False);
            event.xclient.format = 32;
            event.xclient.data.l[0] = XInternAtom(d, "WM_DELETE_WINDOW", False);
            XSendEvent(d, children[i], False, NoEventMask, &event);
            found = true;
        }
        XFree(name);
    }
    XFree(children);
    XCloseDisplay(d);
    return found ? 0 : 1;
}
