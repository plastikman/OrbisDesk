// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "steam/backend/family_groups.h"

#include <cstdint>
#include <algorithm>
#include <set>
#include <vector>

namespace orbisdesk {

// CM's owned_apps is the union of personally owned and borrowed app licenses. shared_apps identifies
// apps that are reachable only through family loans, so remove those before deciding which family-list
// entries should remain labeled as personally owned. GetOwnedGames supplies another authoritative set
// of personally owned game IDs.
inline std::set<std::uint32_t> PersonallyOwnedApps(const std::set<std::uint32_t>& licensed_apps,
                                                   const std::set<std::uint32_t>& shared_licenses,
                                                   const std::vector<std::uint32_t>& owned_games) {
  std::set<std::uint32_t> apps = licensed_apps;
  for (const auto app : shared_licenses) apps.erase(app);
  apps.insert(owned_games.begin(), owned_games.end());
  return apps;
}

// Steam's family endpoint supplies names and types; the CM license list establishes which apps this
// account can actually install. Keep the two sources intersected, and leave owned titles in the owned
// list so they are not mislabeled as borrowed.
inline std::vector<std::uint32_t> FamilyGameApps(const std::set<std::uint32_t>& shared_licenses,
                                                const std::set<std::uint32_t>& owned_apps,
                                                const playden::steam::SharedLibrary* family) {
  std::vector<std::uint32_t> apps;
  if (!family) return apps;
  for (const auto& app : family->apps) {
    if (!shared_licenses.count(app.appid) || owned_apps.count(app.appid) || app.exclude_reason != 0) continue;
    if (app.app_type != playden::steam::kFamilyAppTypeGame && app.app_type != playden::steam::kFamilyAppTypeDemo)
      continue;
    apps.push_back(app.appid);
  }
  std::sort(apps.begin(), apps.end());
  apps.erase(std::unique(apps.begin(), apps.end()), apps.end());
  return apps;
}

}  // namespace orbisdesk
