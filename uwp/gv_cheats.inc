/* Copyright (c) 2026 Skitzelles - part of Game Vault, https://github.com/skitzellez/xbox-game-vault
 * GPL-3.0 like the rest of RetroArch; this notice stays in every copy.
 *
 * Cheats found by themselves (GypsyCrusader 12-11: "DuckStation automatically identifies games and populates
 * their available cheat codes without requiring manual downloads"). When a game starts and has no cheat file of
 * its own yet (<cheats folder>\<core>\<game>.cht), the cheat list of that game is looked up in the libretro
 * cheat database (libretro-database cht, CC-BY-SA 4.0), packed one zip per system. The pack is downloaded once
 * (a few MB) into <cheats folder>\Game Vault packs\<pack tag>. Every file of the same game and region is put
 * together into the game's own cheat file, all OFF; Quick Menu > Cheats then lists them and one press turns a
 * cheat on (apply after toggle). RetroArch keeps the player's on/off in that file and applies the ones left on
 * at the next start (apply after load).
 * The lookup runs on its own thread: the game never waits. A test hook: LocalState\cheats-url.txt holds another
 * pack address. Included by uwp_main.cpp. */

#include <winrt/Windows.Web.Http.h>
#include <winrt/Windows.Storage.Streams.h>
#include <atomic>
#include <mutex>
#include <thread>

static const char *const kGvCheatPackTag = "gv-cheats-1";
static const char *const kGvCheatPackBase =
      "https://github.com/skitzellez/RetroArch-GameVault/releases/download/gv-cheats-1/";

struct GvCheatCore
{
   const char *core;    /* library name or core file name */
   const char *systems; /* libretro-database systems, '|' between */
};
static const GvCheatCore kGvCheatCores[] = {
#include "gv_cheats_table.inc"
};

static std::mutex        s_cheat_mutex;
static std::atomic<int>  s_cheat_gen{0};      /* one number per lookup; a newer game drops an older result */
static int               s_cheat_ready_gen = -1;
static std::string       s_cheat_ready_file;  /* the game's own cheat file, written */
static unsigned          s_cheat_ready_count;

static std::string GvLower(std::string s)
{
   for (char &c : s)
      c = (char)tolower((unsigned char)c);
   return s;
}

static std::string GvTrim(const std::string &s)
{
   size_t a = s.find_first_not_of(" \t_"), b = s.find_last_not_of(" \t_");
   return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

/* A name such as "Crash Bandicoot (USA) (Rev 1) [!]": the title and its (...) groups, lower case */
struct GvGameName
{
   std::string              key;     /* title letters and digits only, "the" moved away */
   std::vector<std::string> tags;    /* the (...) groups, lower case */
   std::vector<std::string> regions; /* words of the groups that name a country or region */
   std::string              device;  /* GameShark, Action Replay... (cheat files only) */
};

static bool GvIsRegion(const std::string &w)
{
   static const char *const k[] = {"usa", "europe", "japan", "world", "asia", "australia", "korea", "brazil",
      "france", "germany", "spain", "italy", "uk", "canada", "netherlands", "sweden", "china", "taiwan",
      "hong kong", "russia", "scandinavia", "portugal", "denmark", "finland", "norway", "greece", "poland",
      "latin america", "mexico", "u", "e", "j", "jp", "us", "eu"};
   for (const char *r : k)
      if (w == r)
         return true;
   return false;
}

static std::string GvRegionWord(const std::string &w)
{
   if (w == "u" || w == "us") return "usa";
   if (w == "e" || w == "eu") return "europe";
   if (w == "j" || w == "jp") return "japan";
   return w;
}

static bool GvIsDevice(const std::string &t)
{
   static const char *const k[] = {"gameshark", "game shark", "action replay", "pro action replay",
      "game genie", "game buster", "code breaker", "codebreaker", "xploder", "rumbles", "duckstation",
      "goldfinger", "gamebuster", "cheats", "par"};
   for (const char *d : k)
      if (t == d)
         return true;
   return false;
}

static std::string GvTitleKey(std::string t)
{
   t = GvLower(GvTrim(t));
   for (const char *art : {", the", ", a", ", an"})   /* "Pagemaster, The" = "The Pagemaster" */
   {
      size_t n = strlen(art);
      if (t.size() > n && t.compare(t.size() - n, n, art) == 0)
         t.erase(t.size() - n);
      std::string mid = std::string(art) + " - ";       /* "Legend of Zelda, The - A Link..." */
      size_t at = t.find(mid);
      if (at != std::string::npos)
         t.erase(at, strlen(art));
   }
   if (t.compare(0, 4, "the ") == 0)
      t.erase(0, 4);
   std::string k;
   for (size_t i = 0; i < t.size(); i++)
   {
      unsigned char c = (unsigned char)t[i];
      if (c == '&')
         k += "and";
      else if (isalnum(c) || c >= 0x80)
         k += (char)c;
   }
   return k;
}

static GvGameName GvParseName(std::string name, bool cheat_file)
{
   GvGameName g;
   for (char &c : name)
      if (c == '_')
         c = ' ';
   size_t cut = name.find_first_of("([");
   g.key = GvTitleKey(cut == std::string::npos ? name : name.substr(0, cut));
   for (size_t at = 0; (at = name.find('(', at)) != std::string::npos;)
   {
      size_t end = name.find(')', at);
      if (end == std::string::npos)
         break;
      g.tags.push_back(GvLower(GvTrim(name.substr(at + 1, end - at - 1))));
      at = end + 1;
   }
   if (cheat_file && !g.tags.empty() && GvIsDevice(g.tags.back()))
   {
      g.device = g.tags.back();
      g.tags.pop_back();
   }
   for (const std::string &t : g.tags)
   {
      size_t s = 0;
      for (;;)
      {
         size_t e = t.find(',', s);
         std::string w = GvTrim(t.substr(s, e == std::string::npos ? std::string::npos : e - s));
         if (GvIsRegion(w))
            g.regions.push_back(GvRegionWord(w));
         if (e == std::string::npos)
            break;
         s = e + 1;
      }
   }
   return g;
}

static bool GvHasTagStarting(const GvGameName &g, const char *start, std::string *out = nullptr)
{
   for (const std::string &t : g.tags)
      if (t.compare(0, strlen(start), start) == 0)
      {
         if (out)
            *out = t;
         return true;
      }
   return false;
}

/* a group that says only where, which language, which disc or which revision: not another edition */
static bool GvPlainTag(const std::string &t)
{
   if (t.compare(0, 4, "disc") == 0 || t.compare(0, 3, "rev") == 0 || t.compare(0, 1, "v") == 0 && t.size() > 1
         && isdigit((unsigned char)t[1]))
      return true;
   size_t s = 0;
   for (;;)   /* every word a region or a two-letter language ("En,Fr,De") */
   {
      size_t e = t.find(',', s);
      std::string w = GvTrim(t.substr(s, e == std::string::npos ? std::string::npos : e - s));
      bool lang = w.size() == 2 && isalpha((unsigned char)w[0]) && isalpha((unsigned char)w[1]);
      if (!GvIsRegion(w) && !lang)
         return false;
      if (e == std::string::npos)
         return true;
      s = e + 1;
   }
}

/* how well a cheat file fits the game; < 0: not this game */
static int GvCheatScore(const GvGameName &game, const GvGameName &cht)
{
   if (game.key.empty() || game.key != cht.key)
      return -1;
   int score = 1000;
   bool chtWorld = std::find(cht.regions.begin(), cht.regions.end(), "world") != cht.regions.end();
   if (!game.regions.empty() && !cht.regions.empty())
   {
      int same = 0;
      for (const std::string &r : game.regions)
         if (std::find(cht.regions.begin(), cht.regions.end(), r) != cht.regions.end())
            same++;
      if (!same && !chtWorld)
         return -1;   /* another country's release: other addresses, its codes could break the game */
      score += 100 + same * 10 - (int)(cht.regions.size() - same);
   }
   else if (game.regions.empty())
   {
      auto has = [&](const char *r) {
         return std::find(cht.regions.begin(), cht.regions.end(), r) != cht.regions.end(); };
      score += has("usa") ? 60 : chtWorld ? 55 : cht.regions.empty() ? 50 : has("europe") ? 40 : 20;
   }
   /* another edition of the game: a demo, a sampler disc, "Arcade Mode" next to "Simulation Mode"... */
   for (const char *odd : {"demo", "beta", "proto", "sample", "preview", "kiosk", "trial"})
      for (const std::string &t : cht.tags)
         if (t.find(odd) != std::string::npos && !GvHasTagStarting(game, t.c_str()))
         {
            score -= 300;
            break;
         }
   for (const std::string &t : cht.tags)
      if (!GvPlainTag(t) && std::find(game.tags.begin(), game.tags.end(), t) == game.tags.end())
         score -= 40;
   for (const std::string &t : game.tags)
      if (!GvPlainTag(t) && std::find(cht.tags.begin(), cht.tags.end(), t) == cht.tags.end())
         score -= 10;
   std::string gRev, cRev, gDisc, cDisc;
   bool hasGRev = GvHasTagStarting(game, "rev", &gRev), hasCRev = GvHasTagStarting(cht, "rev", &cRev);
   if (hasGRev && hasCRev)
      score += gRev == cRev ? 10 : -3;
   else if (hasCRev)
      score -= 5;
   bool hasGDisc = GvHasTagStarting(game, "disc", &gDisc), hasCDisc = GvHasTagStarting(cht, "disc", &cDisc);
   if (hasGDisc && hasCDisc)
      score += gDisc == cDisc ? 5 : -2;
   return score;
}

/* cheat files put together: cheatN_ keys renumbered after the ones before them */
static unsigned GvMergeCheats(const std::string &text, std::string &out_body, unsigned base)
{
   unsigned most = 0;
   size_t at = 0;
   while (at < text.size())
   {
      size_t end = text.find('\n', at);
      std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
      at = end == std::string::npos ? text.size() : end + 1;
      if (!line.empty() && line.back() == '\r')
         line.pop_back();
      if (line.compare(0, 5, "cheat") != 0 || line.size() < 7 || !isdigit((unsigned char)line[5]))
         continue;
      size_t us = line.find('_', 5);
      if (us == std::string::npos)
         continue;
      unsigned n = (unsigned)strtoul(line.c_str() + 5, NULL, 10);
      if (n + 1 > most)
         most = n + 1;
      out_body += "cheat" + std::to_string(base + n) + line.substr(us) + "\n";
   }
   return most;
}

static bool GvWriteFile(const std::string &path, const void *data, size_t size)
{
   std::string part = path + ".part";
   HANDLE h = CreateFile2FromAppW(winrt::to_hstring(part).c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, NULL);
   if (h == INVALID_HANDLE_VALUE)
      return false;
   DWORD w = 0;
   bool ok = WriteFile(h, data, (DWORD)size, &w, NULL) && w == size;
   CloseHandle(h);
   if (ok)
   {
      DeleteFileFromAppW(winrt::to_hstring(path).c_str());
      ok = MoveFileFromAppW(winrt::to_hstring(part).c_str(), winrt::to_hstring(path).c_str()) != 0;
   }
   if (!ok)
      DeleteFileFromAppW(winrt::to_hstring(part).c_str());
   return ok;
}

static void GvMakeFolders(const std::string &dir)
{
   for (size_t at = 3; at <= dir.size(); at++)
      if (at == dir.size() || dir[at] == '\\' || dir[at] == '/')
         CreateDirectoryFromAppW(winrt::to_hstring(dir.substr(0, at)).c_str(), NULL);
}

static std::string GvSlug(const std::string &s)
{
   std::string o;
   for (char c : s)
   {
      if (isalnum((unsigned char)c))
         o += c;
      else if (!o.empty() && o.back() != '_')
         o += '_';
   }
   while (!o.empty() && o.back() == '_')
      o.pop_back();
   return o;
}

/* the system's pack, downloaded the first time (on this thread) */
static std::string GvCheatPack(const std::string &cheat_dir, const std::string &system)
{
   std::string dir  = cheat_dir + "\\Game Vault packs\\" + kGvCheatPackTag;
   std::string file = dir + "\\" + GvSlug(system) + ".zip";
   WIN32_FILE_ATTRIBUTE_DATA d;
   if (GetFileAttributesExFromAppW(winrt::to_hstring(file).c_str(), GetFileExInfoStandard, &d) && d.nFileSizeLow)
      return file;
   std::string base = kGvCheatPackBase;
   {
      std::string test = ReadSmallFile(LocalStateDir() + "\\cheats-url.txt");
      while (!test.empty() && (test.back() == '\n' || test.back() == '\r' || test.back() == ' '))
         test.pop_back();
      if (!test.empty())
         base = test.back() == '/' ? test : test + "/";
   }
   std::string url = base + GvSlug(system) + ".zip";
   try
   {
      using namespace winrt::Windows::Web::Http;
      HttpClient client;
      auto resp = client.GetAsync(winrt::Windows::Foundation::Uri(winrt::to_hstring(url))).get();
      if (!resp.IsSuccessStatusCode())
      {
         RARCH_WARN("[Game Vault] Cheats: pack %s not downloaded (HTTP %d).\n", url.c_str(), (int)resp.StatusCode());
         return std::string();
      }
      auto buf = resp.Content().ReadAsBufferAsync().get();
      if (buf.Length() < 22 || buf.data()[0] != 'P' || buf.data()[1] != 'K')
      {
         RARCH_WARN("[Game Vault] Cheats: pack %s is not a zip.\n", url.c_str());
         return std::string();
      }
      GvMakeFolders(dir);
      if (!GvWriteFile(file, buf.data(), buf.Length()))
      {
         RARCH_WARN("[Game Vault] Cheats: pack could not be saved to %s (%lu).\n", file.c_str(), GetLastError());
         return std::string();
      }
      RARCH_LOG("[Game Vault] Cheats: pack for %s downloaded (%u KB).\n", system.c_str(), buf.Length() / 1024);
      return file;
   }
   catch (...)
   {
      RARCH_WARN("[Game Vault] Cheats: pack %s not downloaded (no network?).\n", url.c_str());
   }
   return std::string();
}

static void GvCheatLookup(int gen, std::string target, std::string game, std::string cheat_dir,
      std::vector<std::string> systems)
{
   winrt::init_apartment(winrt::apartment_type::multi_threaded);
   /* one at a time: two lookups as a game starts both wrote the same .part files (the pack, then the game's own cheat
    * file), and the one that lost (error 32, often the one that counted) gave no cheats. The second now finds the pack
    * the first one saved, and a lookup that a newer one replaced stops here. */
   static std::mutex s_lookup_mutex;
   std::lock_guard<std::mutex> one(s_lookup_mutex);
   if (gen != s_cheat_gen)
      return;
   GvGameName want = GvParseName(game, false);
   RARCH_LOG("[Game Vault] Cheats: looking for \"%s\" (key %s).\n", game.c_str(), want.key.c_str());
   for (const std::string &system : systems)
   {
      if (gen != s_cheat_gen)
         return;
      std::string pack = GvCheatPack(cheat_dir, system);
      if (pack.empty())
         continue;
      struct string_list *list = file_archive_get_file_list(pack.c_str(), "cht");
      if (!list)
         continue;
      int best = -1;
      std::vector<std::pair<int, std::string>> fits;
      for (size_t i = 0; i < list->size; i++)
      {
         const char *entry = list->elems[i].data;
         std::string n = entry;
         if (n.size() > 4)
            n.erase(n.size() - 4);
         int s = GvCheatScore(want, GvParseName(n, true));
         if (s < 0)
            continue;
         fits.push_back({s, entry});
         if (s > best) best = s;
      }
      string_list_free(list);
      if (best < 0)
         continue;
      /* the best file, and the other devices' files for that same release (GameShark + Xploder...) */
      std::string body;
      unsigned total = 0, files = 0;
      GvGameName bestName;
      for (auto &f : fits)
         if (f.first == best)
         {
            void *buf = NULL;
            int64_t len = 0;
            std::string inner = pack + "#" + f.second;
            if (file_archive_compressed_read(inner.c_str(), &buf, NULL, &len) <= 0 || !buf)
               continue;
            std::string text((const char *)buf, (size_t)len);
            free(buf);
            unsigned n = GvMergeCheats(text, body, total);
            if (n)
            {
               total += n;
               files++;
               RARCH_LOG("[Game Vault] Cheats: %u from %s.\n", n, f.second.c_str());
            }
         }
      if (!total)
         continue;
      std::string out = "cheats = \"" + std::to_string(total) + "\"\n\n" + body;
      GvMakeFolders(target.substr(0, target.find_last_of("\\/")));
      if (!GvWriteFile(target, out.data(), out.size()))
      {
         RARCH_WARN("[Game Vault] Cheats: %s could not be written (%lu).\n", target.c_str(), GetLastError());
         return;
      }
      std::lock_guard<std::mutex> lock(s_cheat_mutex);
      s_cheat_ready_gen   = gen;
      s_cheat_ready_file  = target;
      s_cheat_ready_count = total;
      return;
   }
   RARCH_LOG("[Game Vault] Cheats: none in the database for this game.\n");
}

/* cheat_manager.c: the game has no cheat file of its own (target: where it would be) */
extern "C" void gv_cheats_find(const char *target, const char *game, const char *core_name,
      const char *core_path, const char *cheat_dir)
{
   int gen = ++s_cheat_gen;
   if (!target || !*target || !game || !*game || !cheat_dir || !*cheat_dir)
      return;
   settings_t *settings = config_get_ptr();
   settings->bools.apply_cheats_after_toggle = true;   /* one press in Quick Menu > Cheats turns a cheat on */
   std::string file = core_path ? path_basename(core_path) : "";
   size_t cut = file.find("_libretro");
   if (cut != std::string::npos)
      file.erase(cut);
   std::string systems;
   for (const GvCheatCore &c : kGvCheatCores)
      if ((core_name && !strcmp(c.core, core_name)) || (!file.empty() && !_stricmp(c.core, file.c_str())))
      {
         systems = c.systems;
         break;
      }
   if (systems.empty())
   {
      RARCH_LOG("[Game Vault] Cheats: no cheat database for the core %s.\n", core_name ? core_name : "?");
      return;
   }
   std::vector<std::string> list;
   for (size_t at = 0;;)
   {
      size_t bar = systems.find('|', at);
      list.push_back(systems.substr(at, bar == std::string::npos ? std::string::npos : bar - at));
      if (bar == std::string::npos)
         break;
      at = bar + 1;
   }
   std::string name = path_basename(game);
   if (name.size() > 4 && !_stricmp(name.c_str() + name.size() - 4, ".cht"))
      name.erase(name.size() - 4);
   std::thread(GvCheatLookup, gen, std::string(target), name, std::string(cheat_dir), list).detach();
}

/* Game Vault sends the game after RetroArch is up (OnActivated: "Game loaded after the first frames"), and
 * RetroArch reads a game's cheat file only when it starts with a game. Here: half a second into each new game,
 * when its cheat list is still empty, its own file is read (or looked up, above) and the cheats left on applied. */
static std::string s_cheat_seen;
static unsigned    s_cheat_frames;

static void GvCheatsNewGame(void)
{
   runloop_state_t *rs = runloop_state_get_ptr();
   bool loaded = (rs->current_core.flags & RETRO_CORE_FLAG_GAME_LOADED) && rs->name.cheatfile[0];
   if (!loaded)
   {
      s_cheat_seen.clear();
      s_cheat_frames = 0;
      return;
   }
   if (s_cheat_seen == rs->name.cheatfile || ++s_cheat_frames < 30)
      return;
   s_cheat_seen   = rs->name.cheatfile;
   s_cheat_frames = 0;
   if (cheat_manager_get_size() > 0)   /* RetroArch started with this game and read its file already */
      return;
   settings_t *settings = config_get_ptr();
   command_event_init_cheats(settings->bools.apply_cheats_after_load, settings->paths.path_cheat_database, NULL);
}

/* main loop: a finished lookup for the game still playing goes into the cheat list */
static void GvCheatsTick(void)
{
   GvCheatsNewGame();
   std::string file;
   unsigned count;
   {
      std::lock_guard<std::mutex> lock(s_cheat_mutex);
      if (s_cheat_ready_gen < 0)
         return;
      bool current = s_cheat_ready_gen == s_cheat_gen;
      s_cheat_ready_gen = -1;
      if (!current)
         return;
      file  = s_cheat_ready_file;
      count = s_cheat_ready_count;
   }
   if (cheat_manager_get_size() > 0)   /* the player loaded a cheat file meanwhile: theirs stays */
      return;
   if (!cheat_manager_load(file.c_str(), true))
      return;
   RARCH_LOG("[Game Vault] Cheats: %u ready in Quick Menu > Cheats (%s).\n", count, file.c_str());
   char msg[160];
   snprintf(msg, sizeof(msg), "%u cheats found for this game: Quick Menu > Cheats", count);
   runloop_msg_queue_push(msg, strlen(msg), 1, 6 * 60, false, NULL, MESSAGE_QUEUE_ICON_DEFAULT,
         MESSAGE_QUEUE_CATEGORY_INFO);
}
