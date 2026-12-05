/*
 * Copyright (C) 2026 air/OS contributors. SPDX-License-Identifier: BSD-2-Clause
 */

#include "config.h"
#include "StoragePathsHaiku.h"

#if !PLATFORM(HAIKU)

#include <glib.h>
#include <wtf/FileSystem.h>

namespace WebKit {

// Where the shared WebExtensions code keeps its files: under baseDirectory, or
// the user's data (or cache) directory, which the Android embedder points into
// the app's private storage.
String storageDirectoryPathHaiku(bool cache, const String& baseDirectory, const String& directoryName, bool create)
{
    if (directoryName.contains('\0') || baseDirectory.contains('\0') || directoryName.startsWith('/'))
        return { };
    String base = baseDirectory;
    if (base.isEmpty())
        base = String::fromUTF8(cache ? g_get_user_cache_dir() : g_get_user_data_dir());
    auto path = directoryName.isEmpty() ? base : FileSystem::pathByAppendingComponent(base, directoryName);
    if (create && !FileSystem::makeAllDirectories(path))
        return { };
    return path;
}

} // namespace WebKit

#endif
