// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/file_manager_window.h"
#include "xbox/xbox_platform.h"

int main()
{
    // Not on the stack, of which the main thread has little.
    static XboxPlatform platform;
    static FileManagerWindow window(platform);

    window.run();
    platform.returnToDashboard();
    return 0;
}
