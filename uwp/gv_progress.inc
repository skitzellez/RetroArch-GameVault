/* Copyright (c) 2026 Skitzelles - part of Game Vault, https://github.com/skitzellez/xbox-game-vault
 * GPL-3.0 like the rest of RetroArch; this notice stays in every copy.
 *
 * Game Vault Achievements, "Almost There": cheevos.c reports the counted achievements of the game being played (27/30
 * stars) every 20 seconds and when the game closes. The best count of each one goes to
 * games\retroarch\ach-progress\<game id>.txt in the folder Game Vault shares with its emulators; Game Vault shows the
 * closest ones. The best, not the last: every count is 0 again on a title screen. An achievement leaves the file once
 * it is unlocked. Included by uwp_main.cpp; called on the main thread only. */

namespace
{
   struct gv_progress_row { float percent; std::string line; };
   std::map<unsigned, gv_progress_row> gv_progress_rows;
   unsigned gv_progress_game = 0;
   std::string gv_progress_head, gv_progress_last;
   std::wstring gv_progress_path;

   std::string gv_progress_clean(const char *s)
   {
      std::string o = s ? s : "";
      for (char &c : o)
         if ((unsigned char)c < 0x20)
            c = ' ';
      return o;
   }
}

/* a new game (or another player): what its file already holds is where the counts go on from */
extern "C" void gv_progress_begin(unsigned game, const char *title, const char *user)
{
   std::string head = "v1\t" + gv_progress_clean(user) + "\t" + std::to_string(game) + "\t" + gv_progress_clean(title);
   if (game == gv_progress_game && head == gv_progress_head)
      return;
   gv_progress_game = game;
   gv_progress_head = head;
   gv_progress_rows.clear();
   gv_progress_last.clear();
   gv_progress_path.clear();
   try
   {
      std::wstring path = std::wstring(winrt::Windows::Storage::ApplicationData::Current()
            .GetPublisherCacheFolder(L"games").Path()) + L"\\retroarch";
      CreateDirectoryFromAppW(path.c_str(), NULL);
      path += L"\\ach-progress";
      CreateDirectoryFromAppW(path.c_str(), NULL);
      gv_progress_path = path + L"\\" + std::to_wstring(game) + L".txt";
   }
   catch (...)
   {
      return;
   }
   HANDLE f = CreateFileFromAppW(gv_progress_path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
         FILE_ATTRIBUTE_NORMAL, NULL);
   if (f == INVALID_HANDLE_VALUE)
      return;
   std::string text(256 * 1024, '\0');
   DWORD got = 0;
   if (!ReadFile(f, &text[0], (DWORD)text.size(), &got, NULL))
      got = 0;
   CloseHandle(f);
   text.resize(got);
   std::istringstream in(text);
   std::string line;
   if (!std::getline(in, line) || line != head)
      return; /* another player's */
   while (std::getline(in, line))
   {
      unsigned id   = 0;
      float percent = 0;
      if (sscanf(line.c_str(), "%u\t%f\t", &id, &percent) == 2 && id)
         gv_progress_rows[id] = { percent, line };
   }
   gv_progress_last = text;
}

extern "C" void gv_progress_add(unsigned id, float percent, const char *count, const char *badge, const char *title)
{
   auto it = gv_progress_rows.find(id);
   if (it != gv_progress_rows.end() && it->second.percent >= percent)
      return;
   char num[48];
   snprintf(num, sizeof(num), "%u\t%.2f\t", id, percent);
   gv_progress_rows[id] = { percent, num + gv_progress_clean(count) + "\t" + gv_progress_clean(badge) + "\t"
         + gv_progress_clean(title) };
}

extern "C" void gv_progress_unlocked(unsigned id)
{
   gv_progress_rows.erase(id);
}

extern "C" void gv_progress_end(void)
{
   if (gv_progress_path.empty() || (gv_progress_rows.empty() && gv_progress_last.empty()))
      return;
   std::string text = gv_progress_head + "\n";
   for (auto &r : gv_progress_rows)
      text += r.second.line + "\n";
   if (text == gv_progress_last)
      return;
   HANDLE f = CreateFileFromAppW(gv_progress_path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
         FILE_ATTRIBUTE_NORMAL, NULL);
   if (f == INVALID_HANDLE_VALUE)
      return;
   DWORD w = 0;
   WriteFile(f, text.data(), (DWORD)text.size(), &w, NULL);
   CloseHandle(f);
   if (gv_progress_last.empty())
      RARCH_LOG("[Game Vault] Achievement progress is kept for Game Vault (%u counted).\n",
            (unsigned)gv_progress_rows.size());
   gv_progress_last = text;
}
