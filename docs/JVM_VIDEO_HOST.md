# Java display and input host

`aiwnios.runtime.GuestDisplay` implements indexed video and input in Java.
It presents a fixed 640×480 PAL8 screen,
producing RGB Java snapshots. `GuestWindow` is an optional Swing frontend
for those same frames and events. A headless embedding needs no window;
it can inspect a `BufferedImage` and post raw HolyC key codes and mouse events.

## Bindings

Bind the following guest imports to static methods of
`aiwnios/runtime/GuestDisplay`, and enter a `GuestDisplay.Scope` whenever
the owning guest heap is active. The CPU/task remains the scheduler's
responsibility; the display host does not change Fs or Gs.

| HolyC name | Java method |
|---|---|
| `DrawWindowNew` | `drawWindowNew:()V` |
| `UpdateScreen` | `updateScreen:(JJJJ)V` |
| `ScreenUpdateInProgress` | `screenUpdateInProgress:()J` |
| `__GrPaletteColorSet` | `paletteColorSet:(JJ)V` |
| `SetKBCallback` | `setKeyboardCallback:(J)V` |
| `SetMSCallback` | `setMouseCallback:(J)V` |
| `AIWNIOS_SetCaptureMouse` | `setCaptureMouse:(J)V` |

`UpdateScreen` is synchronous. It reads only the
requested rows and width through the supplied stride; the input buffer
must be wholly within a live guest allocation or registered static native
segment. It copies into Java-owned storage before returning. Like SDL,
padded source rows are ignored, out-of-range dimensions are clamped to
640×480, partial frames preserve the rest of the surface, and palette
indices use the low four bits after setting a color. Invalid stride does
not publish a frame. A freed/unregistered/revoked address is rejected
instead of going through an unrestricted raw read.

Input uses the HolyC scancode and modifier contract and its mouse
viewport, wheel, button and relative-motion rules. Event producers can run
on the GUI/host thread; call `drainInput(budget)` inside an active display
and heap scope on the guest event pump. Callback handles are managed-only
`JJ:J` and `JJJJ:J` (the long result is ignored; adapt a generated void
method with a constant zero return). The host owns the handle registrations
and closes them on shutdown. Events queued before registration wait; only
one guest drain runs at a time. Full queues reject posts; the Swing frontend
reports drops and follows focus in its own window, not system-wide input.
Swing can deliver relative deltas but does not grab/warp the OS cursor.
Close the window before closing its display scope/owner.

## Verification

With the ordinary AIR/JVM-enabled native build and its matching x64 HCRT
used **only as an offline compiler/reference**:

```sh
python3 tests/backend/jvm/display_host.py /path/to/aiwnios /path/to/boot-root \
  --jdk /path/to/jdk-27
# Optional Swing smoke test on a desktop or Xvfb:
xvfb-run -a python3 tests/backend/jvm/display_host.py /path/to/aiwnios \
  /path/to/boot-root --jdk /path/to/jdk-27 --desktop
```

The test compiles a guest HolyC frame producer through AIR and runs its
classfiles with JVM verification and native access denied. It compares all
1,536,000 RGB pixels, across full, clipped, palette-only and clamped frames,
against the actual shared C/SDL presenter. It also checks framebuffer bounds,
pre-registration FIFO behavior, independent producer threads, callback
revocation, and static framebuffer lifetimes. The ordered keyboard/mouse
boot probe now delivers input to its original HolyC handlers through these
same production bindings.

This is the video/input host layer. It does not by itself run `KMain`,
manage guest windows, or implement the full HolyC desktop or shell.
