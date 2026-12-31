Name:           biome
Version:        0.9.0
Release:        1%{?dist}
Summary:        Fixed-policy Wayland compositor for Forest

License:        LGPL-3.0-or-later
URL:            https://github.com/nicholasyoder/biome
Source0:        %{url}/archive/v%{version}/%{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  gcc-c++
BuildRequires:  cmake
BuildRequires:  pkgconfig(wlroots-0.20)
BuildRequires:  pkgconfig(wayland-server)
BuildRequires:  pkgconfig(wayland-client)
BuildRequires:  pkgconfig(wayland-protocols)
BuildRequires:  pkgconfig(xkbcommon)
BuildRequires:  pkgconfig(pixman-1)
BuildRequires:  pkgconfig(libinput)
BuildRequires:  pkgconfig(glib-2.0)
BuildRequires:  pkgconfig(gio-2.0)
BuildRequires:  pkgconfig(xcb-ewmh)
BuildRequires:  cmake(Qt6Widgets)
BuildRequires:  cmake(ForestTheme) >= 0.17.0
BuildRequires:  qt6-qtsvg
BuildRequires:  dbus-daemon

Requires:       xorg-x11-server-Xwayland
Requires:       qt6-qtsvg
Recommends:     xdg-desktop-portal
Recommends:     xdg-desktop-portal-wlr

%description
Biome is an opinionated, single-policy Wayland compositor built on
wlroots, used as Forest's compositor. It is not user-configurable
like sway or river; policy is fixed in code.

%prep
%autosetup

%build
%cmake -DCMAKE_BUILD_TYPE=Release -DBIOME_DEV_BUILD=OFF -DBIOME_INTEGRATION_TESTS=ON
%cmake_build

%install
%cmake_install
install -Dpm 0644 debian/man/biome.1 %{buildroot}%{_mandir}/man1/biome.1

%check
%ctest

%files
%license LICENSE
%{_bindir}/biome
%{_mandir}/man1/biome.1*
%dir %{_sysconfdir}/biome
%dir %{_sysconfdir}/biome/conf.d
%dir %{_datadir}/compositor-keybindings
%{_datadir}/compositor-keybindings/biome.json
%{_datadir}/xdg-desktop-portal/biome-portals.conf
%{_datadir}/xdg-desktop-portal/portals/biome.portal

%changelog
* Thu Dec 31 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.9.0-1
- Add multi-column and multi-row window snapping: drag onto interior window
  seams or screen edges to fill available space or reflow into up to four equal
  columns/rows (the top edge maximizes only when no windows are snapped), and
  bind thirds or two-thirds widths in `[Keybindings]`
- Resize snapped windows together: dragging a shared edge resizes the neighbors
  too, and newly snapped windows fill the space that is left
- Give shared screen corners to the first-created layer-shell panel instead of
  the newest, matching sway
- Support `[Theme] scale` and `text_scale` in `Biome.conf` (reloaded live),
  scaling window decorations, menus, and the Alt-Tab switcher to follow
  Forest's global UI size
- Add drop shadows to floating windows, with color, opacity, blur and offset
  set by the theme

* Thu Dec 24 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.8.0-1
- Add color management (`color-management-v1`) and opt-in HDR per output
  (`hdr=true` in `Biome.conf`)
- Add window hotkeys (`Super+Arrows` to snap, maximize, restore and minimize,
  `Alt+F4`, `Alt+Space`), rebindable along with the workspace ones under
  `[Keybindings]` in `Biome.conf`, and `Super+drag` / `Super+right-drag` to
  move and resize
- Add drawing tablet and pen support (`tablet-v2`): pressure, tilt, erasers and
  tablet buttons in apps that support them, and a regular pointer everywhere
  else
- Add input method support (`text-input-v3`, `input-method-v2`) for typing
  Chinese, Japanese, Korean and more with IBus or Fcitx, and for on-screen
  keyboards
- Pick a slightly smaller default scale on laptop screens
- Fix windows, their titlebars and borders, menus and the Alt+Tab switcher
  being slightly blurry at fractional scales, depending on their position and
  size

* Fri Dec 11 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.7.0-1
- Automatically pick a 25%%-step default HiDPI scale in `[1.0, 3.0]` from EDID
  DPI when an unconfigured monitor connects, with sanity guards so TVs and
  malformed EDIDs stay at `1.0`
- Live-reload window titlebars, menus, and the Alt+Tab switcher on
  `QEvent::ApplicationFontChange` and inherit system font sizes instead of
  hardcoding 10 pt
- Add automatic Variable Refresh Rate (VRR / adaptive sync) for fullscreen
  windows on VRR-capable displays, with `Biome.conf` persistence for explicit
  `wlr-output-management-v1` adaptive-sync settings
- Prefer wlroots' Vulkan renderer by default (with automatic fallback to
  GLES2/pixman and `WLR_RENDERER` override support), enabling hardware color
  transforms and shader gamma fallback
- Add per-output late-latching frame pacing (cutting input-to-photon latency
  and keeping mixed-refresh monitors smooth) and explicit-sync commit fence
  gating so a slow GPU app cannot stall the cursor or other windows
- Add supervised crash recovery (`biome --supervise`), keeping the Wayland
  socket open so Qt clients reconnect across compositor restarts, preserving
  session lock state fail-closed, and capping crash loops

* Sun Dec 06 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.6.0-1
- Enable full RELRO linker hardening, run headless integration (including
  GlobalShortcuts portal) tests and deterministic parser fuzz targets in CTest
  and RPM `%%check`, add `qt6-qtsvg` to package dependencies, and reject
  non-finite output scale and refresh values
- Alt+Tab polish (quick taps switch without flashing the switcher, Esc cancels,
  the first Tab starts from the focused window, and a tap onto an X11 window no
  longer leaves Tab stuck down), a 6 px invisible resize border around window
  frames, Caps Lock / Num Lock shared across keyboards, and global shortcuts
  that work on non-Latin layouts
- Fix X11 apps that ask to start fullscreen or maximized, Wine games stuck
  fullscreen after going windowed, and occasional stalls before X11 windows
  appear; X11 apps now follow Biome's cursor theme and size
- Run monitors without a configured mode at their highest refresh rate, apply
  night-light gamma together with frame updates, and use realtime scheduling
  when the system permits it
- Enable touchpad support out of the box (tap-to-click, tap-and-drag,
  two-finger right-click and natural scrolling, disable-while-typing) with
  live-reloaded `[Touchpad]` settings in `Biome.conf`
- Mark windows urgent when an app requests activation with an unknown, expired,
  or rejected xdg-activation token instead of silently dropping the request
- Add `keyboard-shortcuts-inhibit` (so VMs, RDP/VNC, and shortcut recorders can
  capture compositor shortcuts while focused), bump `wl_compositor` to v6 for
  preferred buffer scale and transform hints, and enable
  `color-representation-v1` for accurate video color and alpha handling
- Add explicit sync (`linux-drm-syncobj-v1`) when the renderer and backend
  support DRM syncobj timelines for smoother frame pacing in Vulkan, Wayland,
  and Xwayland apps
- Harden session lock, modal overlays, and icon loading: reject drag-and-drop
  and revoke per-window capture handles while locked, suppress non-VT global
  shortcuts behind exclusive overlay prompts, and guard desktop/icon file
  loading against path traversal, non-regular files, and oversized images
- Recover automatically from GPU resets by recreating the renderer, allocator,
  and outputs instead of freezing the session, and rate-limit repeated GPU
  context-lost log floods
- Add `security-context-v1` and privileged Wayland global filtering so
  sandboxed apps (Flatpak, Snap) and Xwayland cannot access screen capture,
  clipboard snooping, synthetic input, or shell-control protocols

* Wed Dec 02 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.5.0-1
- Add `ext-data-control-v1` for clipboard managers while keeping
  `wlr-data-control-unstable-v1` for legacy clients
- Add virtual input (`virtual-keyboard-unstable-v1` and
  `wlr-virtual-pointer-unstable-v1`) for on-screen keyboards, remote-desktop
  input injection, and accessibility/automation tools
- Trim `biome-portals.conf` to route `GlobalShortcuts` to Biome,
  `ScreenCast`/`Screenshot` to `xdg-desktop-portal-wlr`, and `default` to GTK,
  enabling screen sharing through Biome's existing capture protocols

* Sun Nov 29 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.4.0-1
- Add presentation-time (`wp_presentation` v2) for vsync-aware frame-timing
  feedback in video players, games, and toolkits
- Fall back to the built-in theme when an external theme has no `biome.css`
  layer (even if it has `shared.css`), refresh the built-in theme to match
  Forest's consolidated Round-Dark palette and menu styles, and require
  `ForestTheme >= 0.12.0` at build time
- Honour `[Theme] accent` in `Biome.conf` (reloaded live) so the Alt-Tab and
  window-snap highlights follow a custom accent colour
- Fix window icon lookup picking a `NoDisplay=true` desktop entry over a
  visible app matching by `StartupWMClass`
- Window icons and cursors now reload live: switching the icon theme (via the
  active Qt platform theme or GTK3 fallback) updates open title bars and
  Alt-Tab without restarting, windows that set their app ID/class or X11 icon
  late pick it up live, and cursor theme/size changes prefer
  `~/.icons/default/index.theme` and also refresh the Xwayland cursor
- Add tearing-control-v1: fullscreen games and video players that ask for it
  get immediate (tearing) presentation for lower latency
- Touchscreen support: apps that handle touch get it natively (multi-touch,
  drag-and-drop, dragging a client-drawn title bar), and taps elsewhere act as
  left clicks, so title bars, window buttons and the window menu work by touch.
  Each touchscreen is matched to its monitor automatically, rotation included;
  when that's unclear, Biome asks you to tap a target on the touchscreen once
  and remembers the answer
- Window frames render as four edge strips instead of one window-sized buffer:
  a button hover or title change redraws only the title bar, and a maximized 4K
  window's frame no longer re-renders and uploads ~33 MB per change. Frame
  pixels go to the renderer without a copy, and the Alt-Tab/snap highlight is
  reused while its size is unchanged
- ext-workspace-v1 now uses wlroots' implementation and sends each workspace's
  `id` (its `org.biome.Workspaces` number) and coordinates; outputs join the
  workspace group
- Internal: compositor state split into per-subsystem structs, each removing
  its own listeners at shutdown; headless integration tests (`ctest`) cover
  exit and SIGTERM teardown, window remap, locking with outputs off, lock focus
  across a monitor unplug, and ext-workspace; decoration sizes are cached per
  theme instead of restyling the frame on every read

* Tue Nov 17 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.3.1-1
- Handle SIGTERM/SIGINT with a clean shutdown (logout now runs the normal
  teardown and stops the `-s` command), and fix the Qt/GLib bridge losing an
  event source when a file descriptor number was reused
- Fix Meta/Ctrl/Alt shortcuts (e.g. Meta+L to lock) not working while the
  window menu is open, and Meta then opening the main menu on release
- Session lock: the Alt-Tab switcher, window menu and drag icon now sit below
  the lock screen instead of above it; window captures (ext-foreign-toplevel
  image capture) are blank while locked; a monitor plugged in during an
  abandoned lock shows the red rect; the pointer picks up the surface under it
  on unlock; new popups are refused while locked
- Fix a monitor whose first modeset failed being treated as live: a rejected
  configured mode now retries with the monitor's preferred mode, and if that
  fails too the monitor stays disabled (and is reported so) instead of holding
  windows and layout space. The pointer now picks up the surface under it
  after being pulled back onto a remaining monitor
- Fix layer-shell clients (e.g. another shell's panel) hanging when they unmap
  and re-map a surface, and stop reconfiguring every surface on the output
  twice whenever a new one appears (a notification popping up no longer makes
  every panel recommit). ext-foreign-toplevel-list now reports real titles and
  app ids from the start. Scanout fades only apply to full-output surfaces,
  others use an opacity fade
- Fix X11 windows losing their frame (and shifting content) after leaving
  fullscreen; X11 windows no longer move or resize themselves while maximized,
  fullscreen or snapped, interactive resize respects their min/max size hints,
  and a title change that reused the old text's memory no longer skips the
  title-bar redraw; X11 clients changing their decoration hints now update
  live
- Fix windows staying on the other monitor after a monitor dropped out and
  returned (e.g. a DPMS blank bounce): they now go back to it, unless you
  moved them meanwhile. Fix maximized windows staying a panel-height short
  when the usable area briefly shrank and recovered before the client acked
  the resize
- Fix two windows showing as active in the taskbar after the last window was
  minimized or the screen locked; maximizing a fullscreen window no longer
  shrinks it while fullscreen; dragging a window that mapped maximized no
  longer jumps; Ctrl-Alt-Shift-arrow moves the active window, not an unseen
  one; `MoveToplevelToWorkspace` ignores out-of-range workspaces
- Fix a crash opening the snap menu on a window that had just closed or hidden
  itself, a crash when the pointer left every monitor while dwelling at a snap
  zone, a ~36 KB icon leak per closed window, and a window mapped onto another
  workspace stealing keyboard focus while invisible (it is marked urgent
  instead); a window that hides and reappears now comes back as a fresh one
  (not maximized/fullscreen/snapped/minimized)
- Fix global shortcuts with Shift+letter never firing and letter shortcuts
  dying under Caps Lock; `SHIFT+1` and `SHIFT+exclam` both match now
- GlobalShortcuts portal: refuse bare-key shortcuts (no non-Shift modifier,
  other than F-keys, XF86 keys, Print/Pause) and triggers with empty parts
  like `CTRL+`; fix the `ListShortcuts`/`ConfigureShortcuts` signatures and
  export the interface `version`
- Match global-shortcut key names case-insensitively, so lowercase triggers
  like `CTRL+escape` and `xf86audiomute` bind (only exact-case keysym names
  did before)
- Fix a shortcut staying "held" when its keyboard was unplugged mid-press, and
  the seat still advertising a keyboard after the last one was removed
- Fix an abort on exit (every time the greeter's biome hands off to the
  session): wlroots' listener asserts on teardown
- Fix a crash when a window that hid itself without closing (unmapped) then
  asked to be minimized or maximized, and stop such hidden windows leaving
  their title bar on screen or staying in Alt-Tab
- Fix a crash when a monitor was unplugged (or dropped out on wake) while the
  screen was locked, and a black lock screen when a disabled monitor's blank
  lock rect landed over another monitor
- Fix the screen staying locked after a correct password when the lock started
  with every monitor off (Forest's lock-on-display-off): the `locked` event
  was never sent
- Fix keystrokes typed on the lock screen going to a background app when one
  of its menus was open as the lock started, or to the panel once that menu
  closed; the lock screen now always gets the keyboard, including when its
  monitor is unplugged. The Alt-Tab switcher closes on lock
- Fix a crash when an app bound a global shortcut without a description
  through the GlobalShortcuts portal

* Fri Nov 13 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.3.0-1
- Add content-type-v1 and alpha-modifier-v1 (clients can now set per-surface
  opacity)
- Read the theme's [Palette]: it sets the app palette, and the window-snap and
  Alt-Tab highlight color now follows the theme's highlight color. Theme
  loading now comes from Forest's forest-theme library (new build dependency:
  forest-theme-devel)
- Add a compositor-side window menu (restore/maximize, minimize, move, resize,
  always on top, move to workspace, close), opened by right-clicking the
  titlebar, clicking the titlebar icon, or a client-side-decorated app's own
  titlebar menu; styled by the theme's shared.css, shared with Forest
- Add always-on-top windows
- Add window snapping: drag a titlebar to a screen edge or corner (with a
  preview) to tile to a half, quarter or maximize, or right-click /
  press-and-hold the maximize button for a snap menu with layout icons
- Add ext-image-copy-capture-v1 with per-window and per-output capture
  sources; hidden (minimized or other-workspace) windows capture too

* Wed Nov 11 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.2.1-1
- Port to Fedora 45 and wlroots 0.20
- Fix a crash when a layer-shell popup was created (xdg_popup unconstraining
  now deferred to the initial commit)
- Force DRM Broadcast RGB to Full; per-output rgb_range override in Biome.conf

* Mon Nov 09 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.2.0-1
- Protocols: xdg-activation-v1, wlr-data-control, pointer-constraints,
  relative-pointer, pointer-gestures, wlr-gamma-control, single-pixel-buffer,
  xdg-shell v6
- Decorations: load external layered QSS themes with live reload, render at
  the output's scale
- GlobalShortcuts: Deactivated on key release, idempotent BindShortcuts,
  reject colliding bindings
- Enforce layer-shell keyboard_interactivity; many output, Xwayland and
  fullscreen fixes (see debian/changelog)

* Mon Oct 05 2026 Nicholas Yoder <nicholasyoder@proton.me> - 0.1.0-1
- First release: a fixed-policy floating Wayland compositor on wlroots,
  built as the compositor for the Forest desktop
