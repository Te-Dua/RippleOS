# PebbleOS Architecture Deep Dive

This document describes how PebbleOS works internally: boot sequence, task model,
event system, rendering pipeline, memory layout, service architecture, and UI framework.

---

## Table of Contents

1. [System Overview](#1-system-overview)
2. [Boot Sequence](#2-boot-sequence)
3. [Task Model](#3-task-model)
4. [Event System](#4-event-system)
5. [App Loading & Execution](#5-app-loading--execution)
6. [Display & Rendering Pipeline](#6-display--rendering-pipeline)
7. [Compositor State Machine](#7-compositor-state-machine)
8. [Memory Layout & Isolation](#8-memory-layout--isolation)
9. [Service Architecture](#9-service-architecture)
10. [UI Framework (Window / Layer)](#10-ui-framework-window--layer)
11. [Key Files Reference](#11-key-files-reference)

---

## 1. System Overview

PebbleOS is a real-time operating system for smartwatches, built on FreeRTOS. It was
originally designed for ARM Cortex-M microcontrollers (STM32, nRF52) and has been
ported to RISC-V (rv32imac) on QEMU.

Key architectural properties:

- **Event-driven**: No polling; everything flows through event queues
- **Multi-task**: FreeRTOS tasks with priority-based preemptive scheduling
- **Memory-isolated**: MPU separates kernel from apps (ARM); stubs on RISC-V
- **Single-app foreground**: One app visible at a time, plus optional modal overlays
- **Compositor-based rendering**: Apps render to their own framebuffer; compositor
  copies to display
- **Position-independent apps**: Apps compiled as PIC, relocated at load time

---

## 2. Boot Sequence

### Phase 1: Hardware Init (before FreeRTOS)

```
_start (startup assembly)
  |-- Set up stack pointer
  |-- Copy .data from flash to RAM
  |-- Zero .bss
  |-- Set up trap/interrupt vector
  |-- Jump to main()

main() [src/fw/main.c]
  |-- soc_early_init()           // SOC-specific hardware
  |-- Set up vector table        // ARM: SCB->VTOR; RISC-V: mtvec CSR
  |-- enable_fault_handlers()    // Install exception handlers
  |-- kernel_heap_init()         // Initialize kernel malloc heap
  |-- mbuf_init()                // Message buffer pool
  |-- delay_init()               // Microsecond delay calibration
  |-- dbgserial_init()           // Debug serial (UART)
  |-- pulse_early_init()         // Pulse debug protocol
  |-- rtc_init()                 // Real-time clock
  |-- Create KernelMain task     // FreeRTOS task at highest priority
  |-- vTaskStartScheduler()      // Start FreeRTOS (never returns)
```

### Phase 2: Main Task Init (FreeRTOS running)

```
main_task() -> prv_main_task_init()
  |-- task_init()                     // Task infrastructure
  |-- memory_layout_setup_mpu()       // Configure MPU regions
  |-- board_early_init()              // Board-specific early init
  |-- kernel_applib_init()            // App library support
  |-- system_task_init()              // System background task
  |-- events_init()                   // Create event queues
  |-- new_timer_service_init()        // Software timer service
  |-- init_drivers()                  // All hardware drivers:
  |   |-- battery_init()
  |   |-- accel_init()
  |   |-- display_init()             // Display driver + boot splash
  |   |-- audio_init()
  |   \-- ... more drivers
  |-- services_early_init()           // Filesystem (PFS)
  |-- resource_init()                 // System resources (fonts, icons)
  |-- compositor_init()               // Display compositor
  |-- kernel_ui_init()                // Kernel UI (GContext, animations)
  |-- bt_driver_init()                // Bluetooth driver
  |-- services_init()                 // All services (20+ subsystems)
  |-- debounced_button_init()         // Button input with debouncing
  |-- launcher_main_loop()            // Enter main event loop
```

### Phase 3: Launcher & Event Loop

```
launcher_main_loop() [src/fw/kernel/event_loop.c]
  |-- prv_launcher_main_loop_init()
  |   |-- process_manager_init()
  |   |-- app_manager_init()
  |   |-- worker_manager_init()
  |   |-- battery_monitor_init()
  |   |-- modal_manager_init()
  |   |-- shell_event_loop_init()
  |   |-- app_manager_start_first_app()  // Launch the Launcher app
  |   \-- worker_manager_launch()
  |
  |-- Event loop (infinite):
      |-- event_take_timeout(1000ms)     // Wait for event
      |-- prv_handle_event()             // Dispatch to handlers
      |-- modal_manager_event_loop_upkeep()
      \-- mcu_fpu_cleanup()
```

---

## 3. Task Model

PebbleOS defines 9 task types on FreeRTOS:

```
PebbleTask_KernelMain       // Primary kernel task. Runs event loop, compositor,
                             // service handlers. Highest priority.

PebbleTask_KernelBackground // Background kernel work (lower priority than main).

PebbleTask_App              // Runs the current foreground app (watchface or app).
                             // Unprivileged on ARM (MPU-restricted).

PebbleTask_Worker           // Runs app worker threads (background app processing).
                             // Unprivileged on ARM.

PebbleTask_BTHost           // Bluetooth Host stack processing.
PebbleTask_BTController     // Bluetooth Controller layer.
PebbleTask_BTHCI            // Bluetooth HCI (Host Controller Interface).

PebbleTask_NewTimers        // Software timer service task.
PebbleTask_PULSE            // PULSE debug/profiling protocol.
```

### Task Creation

On ARM, tasks are created with `xTaskCreateRestricted()` which configures MPU regions
per-task. On RISC-V, `xTaskCreate()` is used (no MPU).

Each task gets MPU regions for:
- App RAM region (read-write for App task, no access for others)
- Worker RAM region (read-write for Worker task, no access for others)
- Stack guard region (no-access page at bottom of stack)

### Inter-Task Communication

Tasks communicate via:
- **Event queues** (FreeRTOS queues): Structured `PebbleEvent` messages
- **Callback events**: `process_manager_send_callback_event_to_process()` posts a
  function pointer + context to run on the target task
- **Shared memory**: App framebuffer is in app RAM, read by compositor on KernelMain

---

## 4. Event System

### Queue Architecture

```
                    +--------------------------+
                    |   s_system_event_queue_set  |  (FreeRTOS QueueSet)
                    +--------------------------+
                         |    |    |    |
              +----------+    |    |    +----------+
              |               |    |               |
  +-----------+--+  +---------+-+  +--+---------+  +--+-----------+
  | from_kernel  |  |  kernel   |  |  from_app  |  | from_worker  |
  | (14 entries) |  | (32 entries) | (10 entries)|  | (5 entries)  |
  +--------------+  +-----------+  +------------+  +--------------+
       ^                 ^               ^               ^
       |                 |               |               |
   KernelMain        Drivers/ISR      App task       Worker task
   (self-post)       Services
```

**Priority order** (checked in this order):
1. `from_kernel` - KernelMain posting to itself (prevents deadlock)
2. `kernel` - Events from drivers, ISRs, services
3. `from_app` - Events from the app task
4. `from_worker` - Events from the worker task

### Key Event Types

| Event | Direction | Purpose |
|-------|-----------|---------|
| `PEBBLE_RENDER_REQUEST_EVENT` | Kernel -> App | "Please render yourself" |
| `PEBBLE_RENDER_READY_EVENT` | App -> Kernel | "I've finished rendering" |
| `PEBBLE_RENDER_FINISHED_EVENT` | Kernel -> App | "Display updated, you can modify framebuffer" |
| `PEBBLE_BUTTON_DOWN_EVENT` | Kernel -> App | Button press |
| `PEBBLE_BUTTON_UP_EVENT` | Kernel -> App | Button release |
| `PEBBLE_APP_LAUNCH_EVENT` | Any -> Kernel | Request to launch an app |
| `PEBBLE_TICK_EVENT` | Kernel -> App | Timer tick (second/minute/hour) |
| `PEBBLE_CALLBACK_EVENT` | Any -> Any | Generic callback (function pointer) |
| `PEBBLE_SET_TIME_EVENT` | Kernel -> Services | RTC time changed |
| `PEBBLE_BT_CONNECTION_EVENT` | BT -> Kernel | Bluetooth connect/disconnect |

### Event Routing

The main event loop dispatches events through two handler chains:

1. **Minimal handler** (`prv_minimal_event_handler`): Buttons, battery, render,
   launch, callbacks, modals
2. **Extended handler** (`prv_extended_event_handler`): Time changes, BLE events,
   firmware updates, app messages

Events can be **masked** per-task using `task_mask_set` / `task_mask_clear`. During
modal transitions, app button events are masked to prevent interaction.

---

## 5. App Loading & Execution

### App Types

1. **Builtin (System) Apps**: Compiled into firmware. `process_storage == ProcessStorageBuiltin`.
   Entry point is a direct function pointer (`app_md->main_func`).
   Examples: Launcher, Settings, Music, Notifications.

2. **Flash Apps**: Installed by user via phone. Stored in PFS filesystem as `appN` files.
   Loaded into app RAM, relocated, checksum-verified.

3. **Resource Apps**: Stored as firmware resources. Loaded similarly to flash apps.

### Loading Flow

```
app_manager_start_first_app()
  |-- Selects app to launch (Launcher on boot)
  |-- Creates App task via pebble_task_create(PebbleTask_App, ...)
  |-- App task entry: prv_app_task_main()
      |-- app_state_init()           // Initialize app state
      |-- process_loader_load()      // Load app binary
      |   |-- If builtin: return app_md->main_func directly
      |   |-- If flash: read from PFS, verify CRC, relocate
      |   |   |-- Patch system API jump table address
      |   |   |-- Apply relocation entries (PIC fixup)
      |   |   |-- Zero .bss section
      |   |   \-- Set THUMB bit on entry point (ARM)
      |   \-- If resource: load from resource, same reloc process
      |-- Switch to unprivileged mode (ARM only)
      |-- Call app's main() function
```

### App Lifecycle

```
App main()
  |-- Initialize data structures
  |-- Create Window
  |-- Push Window onto stack
  |   |-- window_load handler called
  |   |   |-- Create layers, set up UI
  |   |   \-- Layer tree built
  |   \-- window_appear handler called
  |-- app_event_loop()              // Enter app event loop
      |-- event_loop_upkeep()       // Check if render needed
      |   |-- prv_render_app()      // If dirty:
      |   |   |-- window_render()   //   Render all layers
      |   |   |-- Post PEBBLE_RENDER_READY_EVENT to kernel
      |   |   \-- Wait for PEBBLE_RENDER_FINISHED_EVENT
      |   \-- Return
      |-- Wait for next event (button, tick, callback, ...)
      |-- Handle event
      |-- Mark layers dirty if needed
      \-- Loop
```

### App Registry

System apps are registered in `system_app_registry_list.auto.h` (auto-generated from
`system_app_registry_list.json`). Each entry has:

```c
static const AppRegistryEntry APP_RECORDS[] = {
  {
    .id = APP_ID_LAUNCHER_MENU,
    .type = AppInstallStorageFw,          // Builtin
    .md_fn = &launcher_menu_app_get_app_info,  // Returns PebbleProcessMd*
    .color.argb = GColorClearARGB8,
  },
  // ... 25+ system apps
};
```

---

## 6. Display & Rendering Pipeline

### Full Pipeline

```
 App Task                    Kernel Main Task              Display Driver
 --------                    ----------------              --------------

 1. Mark layer dirty
    (layer_mark_dirty)

 2. event_loop_upkeep()
    detects dirty flag
         |
 3. prv_render_app()
    walks layer tree,
    draws to app FB
         |
 4. Post RENDER_READY -----> 5. compositor_app_render_ready()
    event to kernel              |
                                 6. compositor_render_app()
                                    |-- memset dest FB to black
                                    |-- Copy app FB to compositor FB
                                    |   (handles scaling, bezel)
                                    |-- Render modals on top (if any)
                                    \-- framebuffer_dirty_all()
                                 |
                                 7. prv_compositor_flush()
                                    |-- compositor_display_update()
                                         |
                                         8. display_update() --------> 9. Convert 1bpp
                                            (platform driver)             to XRGB8888
                                                                          Write to ramfb
                                                                          (or SPI to LCD)
                                 |
 10. Receive                 <-- Post RENDER_FINISHED
     RENDER_FINISHED             event to app
     event. App can now
     modify its framebuffer.
```

### Framebuffer Format

- **Internal**: 1-bit monochrome (CONFIG_SCREEN_COLOR_DEPTH_BITS=1 for this board)
  - Other Pebble models: 1bpp (OG Pebble), 8bpp (Pebble Time/Round)
- **Display output** (QEMU): Converted to XRGB8888 (32-bit) for ramfb
- **Size**: DISP_COLS x DISP_ROWS = 144 x 168 pixels
- **Stride**: `(DISP_COLS * bpp + 7) / 8` bytes per row (18 bytes for 1bpp)

### Compositor Framebuffer

The compositor maintains a single root framebuffer `s_framebuffer`:

```c
static FrameBuffer s_framebuffer;  // Initialized in compositor_init()
```

Apps write to their own framebuffer in app memory. The compositor reads this via
`compositor_scaled_app_fb_copy()` which handles:
- Direct copy (same resolution)
- Bilinear scaling (if app resolution differs from display)
- Bezel centering (black borders for smaller apps)
- Timeline peek squeeze/shift modes

---

## 7. Compositor State Machine

```
                         +----------------------------+
                         |  CompositorState_App       |
                   +---->|  (Normal app rendering)    |<----+
                   |     +----------------------------+     |
                   |        |                    ^          |
            App    |        | Modal              | Modal    | Transition
            launch |        | appears            | closes   | completes
                   |        v                    |          |
  +----------------+--+  +--------------------+ |  +-------+----------+
  | AppTransition     |  | AppAndModal        |-+  | Transitioning    |
  | Pending           |  | (transparent modal)|    | (animation       |
  | (waiting for      |  +--------------------+    |  running)        |
  |  first frame)     |     |                      +------------------+
  +-------------------+     | Modal becomes opaque       ^
            |               v                            |
            |          +--------------------+            |
            +--------->| Modal              |   Transition start
                       | (opaque modal only)|------------+
                       +--------------------+
```

**States**:
- `App`: Normal rendering. App framebuffer copied to display.
- `Modal`: Only modal windows rendered (opaque modal covers app).
- `AppAndModal`: App visible through transparent modal overlay.
- `AppTransitionPending`: Waiting for newly launched app to render its first frame.
- `Transitioning`: Running a transition animation between apps.

**Deferred rendering**: When `display_update()` is in progress, new render requests
are queued in a `DeferredRender` struct and processed when the display update completes.

---

## 8. Memory Layout & Isolation

### RAM Regions (ARM with MPU)

```
+------------------+  High address
|  Kernel Stack    |  (KernelMain, KernelBG task stacks)
+------------------+
|  Kernel Heap     |  kernel_malloc() / kernel_free()
+------------------+
|  Kernel .bss     |  Static kernel data
+------------------+
|  Kernel .data    |  Initialized kernel data
+------------------+
|  Worker RAM      |  Worker code + data + heap + stack
|  [MPU protected] |  (only Worker task has read-write)
+------------------+
|  App RAM         |  App code + data + heap + stack
|  [MPU protected] |  (only App task has read-write)
+------------------+
|  Stack guards    |  No-access regions at stack bottoms
+------------------+  Low address
```

### MPU Configuration Per Task

| Task | App RAM | Worker RAM | Stack Guard |
|------|---------|------------|-------------|
| KernelMain | No access | No access | Kernel stack guard |
| KernelBG | No access | No access | KernelBG stack guard |
| App | **Read-Write** | No access | App stack guard |
| Worker | No access | **Read-Write** | Worker stack guard |
| BT tasks | No access | No access | None |

On RISC-V QEMU: All regions are accessible (no PMP). The stubs in `mpu_riscv.c`
are no-ops.

### Heap Architecture

- **Kernel heap**: Single heap for all privileged code. Protected by interrupt
  masking (BASEPRI on ARM, MIE on RISC-V). Allocated with `kernel_malloc()`.
- **App heap**: Separate heap in app RAM. Allocated with `app_malloc()`.
  Freed when app exits.
- **Worker heap**: Separate heap in worker RAM.

---

## 9. Service Architecture

### Service Init Order (services_normal_init)

```
 1. persist_service_init()          // Persistent key-value storage
 2. app_install_manager_init()      // App install/uninstall tracking
 3. blob_db_init()                  // BlobDB (timeline, weather, etc.)
 4. app_cache_init()                // Caches installed app list
 5. phone_call_service_init()       // Incoming call notifications
 6. music_service_init()            // Now Playing controls
 7. alarms_init()                   // Alarm management
 8. timeline_event_init()           // Calendar/timeline integration
 9. dls_init()                      // Data logging service
10. wakeup_init()                   // Scheduled wakeup events
11. app_order_init()                // App list ordering
12. activity_init() [DEFERRED]      // Health/activity (waits for valid time)
13. notifications_init()            // Notification system
14. alerts_init()                   // Alert popups
15. send_text_init()                // SMS reply
16. protobuf_log_init()             // Debug logging
17. weather_service_init()          // Weather data
18. speaker_service_init()          // Audio playback
19. voice_service_init() [if MIC]   // Voice recognition
20. app_glance_service_init()       // Quick Glance feature
21. powermode_service_init()        // Power mode management
```

### Service Run Levels

Services can be enabled/disabled based on system state:

| Run Level | Active Services |
|-----------|----------------|
| **LowPower** | Alarms, orientation |
| **Stationary** | + Wakeup, activity, stationary detection |
| **Normal** | + Data logging, BlobDB (all services) |

### Skipped on RISC-V

- `accel_manager_init()` - No accelerometer hardware
- `light_init()` - No backlight hardware
- `bt_persistent_storage_init()` - No Bluetooth
- `bt_ctl_init()` - No Bluetooth

---

## 10. UI Framework (Window / Layer)

### Window

A Window is the top-level UI container. It fills the entire screen.

```c
typedef struct Window {
  Layer layer;                    // Root layer (covers full screen)
  WindowHandlers window_handlers; // Lifecycle callbacks
  ClickConfigProvider click_config_provider; // Button handler setup
  void *user_data;               // App-specific data
  GColor background_color;
  bool is_loaded;
  bool on_screen;
  bool overrides_back_button;
} Window;
```

**Lifecycle**:
```
window_init()           // Create window
app_window_stack_push() // Push onto stack
  -> .load handler      // First push: create UI, allocate resources
  -> .appear handler    // Window becomes visible

... (user interacts, events processed) ...

app_window_stack_pop()  // Pop from stack
  -> .disappear handler // Window hidden
  -> .unload handler    // Final: destroy UI, free resources
```

### Layer

A Layer is a drawable rectangle in the UI tree.

```c
typedef struct Layer {
  GRect bounds;          // Content rectangle (local coordinates)
  GRect frame;           // Position in parent (parent coordinates)
  LayerUpdateProc update_proc; // Draw callback
  struct Layer *parent;
  struct Layer *first_child;
  struct Layer *next_sibling;
  struct Window *window;
  bool hidden;
  bool clips;            // Clip children to bounds
  bool is_highlighted;   // For menu selection
} Layer;
```

**Rendering**: Tree traversal from root. Each layer's `update_proc` receives a
`GContext` for drawing. Children are rendered after parent (painter's algorithm).

### Common Layer Types

| Type | File | Purpose |
|------|------|---------|
| `TextLayer` | `text_layer.c` | Renders text with font, color, alignment |
| `BitmapLayer` | `bitmap_layer.c` | Renders a GBitmap image |
| `MenuLayer` | `menu_layer.c` | Scrollable list with selection highlight |
| `ScrollLayer` | `scroll_layer.c` | Scrollable content container |
| `ActionBarLayer` | `action_bar_layer.c` | Right-side action buttons |
| `StatusBarLayer` | `status_bar_layer.c` | Top status bar |
| `ContentIndicator` | `content_indicator.c` | Scroll arrows (round displays) |

### Click Handling

```c
// Window sets click config provider:
window_set_click_config_provider(window, my_click_config);

// Provider registers button handlers:
void my_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_SELECT, select_handler);
  window_single_click_subscribe(BUTTON_ID_UP, up_handler);
  window_single_click_subscribe(BUTTON_ID_DOWN, down_handler);
}
```

Buttons: `BUTTON_ID_BACK`, `BUTTON_ID_UP`, `BUTTON_ID_SELECT`, `BUTTON_ID_DOWN`.

### Graphics Context (GContext)

All drawing goes through `GContext`:

```c
void my_update_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);
  graphics_context_set_text_color(ctx, GColorWhite);
  graphics_draw_text(ctx, "Hello", font, bounds, ...);
}
```

---

## 11. Key Files Reference

### Boot & Kernel

| File | Lines | Description |
|------|-------|-------------|
| `src/fw/main.c` | ~400 | Entry point, boot sequence, main task init |
| `src/fw/kernel/event_loop.c` | ~617 | Main event loop, event dispatch, launcher init |
| `src/fw/kernel/events.c` | ~200 | Event queue management, put/take/ISR APIs |
| `src/fw/kernel/events.h` | ~600 | All PebbleEvent type definitions (70+ events) |
| `src/fw/kernel/pebble_tasks.c` | ~350 | Task creation, registration, CPU stats |
| `src/fw/kernel/pebble_tasks.h` | ~60 | PebbleTask enum, task handle API |
| `src/fw/kernel/memory_layout.c` | ~200 | MPU configuration, memory region definitions |
| `src/fw/kernel/pbl_malloc.c` | ~150 | Kernel/app heap allocation wrappers |

### Process Management

| File | Lines | Description |
|------|-------|-------------|
| `src/fw/process_management/app_manager.c` | ~969 | App lifecycle: launch, stop, task main |
| `src/fw/services/process_management/process_loader_storage.c` | ~193 | Binary loading: flash, resource, relocation |
| `src/fw/process_management/app_install_manager.c` | ~800 | App registry, install/uninstall, enumeration |
| `src/fw/process_management/app_menu_data_source.c` | ~500 | App list data source for menu layers |

### Display & Compositor

| File | Lines | Description |
|------|-------|-------------|
| `src/fw/services/compositor/compositor.c` | ~797 | Compositor state machine, render pipeline |
| `src/fw/services/compositor/compositor_display.c` | ~100 | Display update interface |
| `src/fw/drivers/qemu/qemu_display_riscv.c` | ~280 | RISC-V QEMU ramfb display driver |

### UI Framework

| File | Lines | Description |
|------|-------|-------------|
| `src/fw/applib/ui/window.c` | ~400 | Window lifecycle, rendering |
| `src/fw/applib/ui/layer.c` | ~500 | Layer tree, frame/bounds, rendering |
| `src/fw/applib/ui/menu_layer.c` | ~1400 | Menu layer with scrolling, selection |
| `src/fw/applib/ui/scroll_layer.c` | ~400 | Scrollable content container |
| `src/fw/applib/app.c` | ~300 | App event loop, render scheduling |

### Services

| File | Lines | Description |
|------|-------|-------------|
| `src/fw/services/services_normal/service.c` | ~175 | Service initialization and runlevel management |
| `src/fw/shell/normal/shell_event_loop.c` | ~200 | Shell-level event routing |
| `src/fw/services/bluetooth/bluetooth_persistent_storage_normal.c` | ~1500 | BT pairing DB, capabilities cache |

### Launcher App

| File | Lines | Description |
|------|-------|-------------|
| `src/fw/apps/system/launcher/default/launcher.c` | ~215 | Launcher app: window, data source, lifecycle |
| `src/fw/apps/system/launcher/default/menu_layer.c` | ~380 | Launcher menu: init, draw, selection, glances |
