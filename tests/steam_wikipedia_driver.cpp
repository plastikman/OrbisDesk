// SPDX-License-Identifier: GPL-3.0-or-later
// The cover search's Wikipedia half (native/steam/steam_nonsteam.cpp) as a command for
// tests/test_steam_wikipedia_live.py, which fetches what it asks for: `plan <name> <program> <named>` prints a
// "<term>\t<url>" line per request, in the order Big Picture makes them; `parse <name> <program> <named> <term> <file>`
// prints a "<title>\t<image>\t<width>\t<height>" line per cover the reply gives. Built against the code before
// 2026-11-29 (no WIKIPEDIA_TITLES: search only, one request per StoreSearchTerms term) and after.
#include <stdio.h>

#include <fstream>
#include <sstream>
#include <string>

#include "steam_nonsteam.h"

int main(int argc, char** argv) {
  using namespace orbisdesk;
  if (argc >= 5 && std::string(argv[1]) == "plan") {
    const std::string name = argv[2], program = argv[3];
    const bool named = std::string(argv[4]) == "1";
#ifdef WIKIPEDIA_TITLES
    for (const auto& term : WikipediaTerms(name, program, named)) {
      printf("%s\t%s\n", term.c_str(), WikipediaTitleUrl(term).c_str());
      printf("%s\t%s\n", term.c_str(), WikipediaSearchUrl(term).c_str());
    }
#else
    for (const auto& term : StoreSearchTerms(name, program, named)) printf("%s\t%s\n", term.c_str(), WikipediaSearchUrl(term).c_str());
#endif
    return 0;
  }
  if (argc >= 7 && std::string(argv[1]) == "parse") {
    std::ifstream file(argv[6], std::ios::binary);
    std::stringstream body;
    body << file.rdbuf();
#ifdef WIKIPEDIA_TITLES
    const auto covers = ParseWikipediaCovers(body.str(), argv[2], argv[3], std::string(argv[4]) == "1", argv[5]);
#else
    const auto covers = ParseWikipediaCovers(body.str(), argv[2], argv[3], std::string(argv[4]) == "1");
#endif
    for (const auto& c : covers) printf("%s\t%s\t%d\t%d\n", c.title.c_str(), c.image.c_str(), c.width, c.height);
    return 0;
  }
  fprintf(stderr, "usage: plan <name> <program> <0|1> | parse <name> <program> <0|1> <term> <file>\n");
  return 2;
}
