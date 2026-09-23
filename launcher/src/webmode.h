#pragma once
namespace webmode {
// Start a Wi-Fi access point with the management page. Exits (by restarting
// into the launcher) on a long press, "Exit" on the page, or a boot request.
[[noreturn]] void run();
}
