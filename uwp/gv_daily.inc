/* Copyright (c) 2026 Skitzelles - part of Game Vault, https://github.com/skitzellez/xbox-game-vault
 * GPL-3.0 like the rest of RetroArch; this notice stays in every copy.
 *
 * Game Vault Daily Challenge: cheevos.c calls gv_daily_write with one line for every leaderboard run that
 * RetroAchievements has taken (leaderboard id, value, shown score, game md5, user, rank). The line is added to
 * games\retroarch\daily-result.txt in the folder Game Vault shares with its emulators; Game Vault reads it after
 * the game, sends today's run to its Daily Challenge board and deletes the file. No login token is written.
 * Included by uwp_main.cpp. */

extern "C" void gv_daily_write(const char *line)
{
   if (!line || !*line)
      return;
   RARCH_LOG("[Game Vault] Daily Challenge: leaderboard run taken: %s", line);
   try
   {
      std::wstring path = std::wstring(winrt::Windows::Storage::ApplicationData::Current()
            .GetPublisherCacheFolder(L"games").Path()) + L"\\retroarch";
      CreateDirectoryFromAppW(path.c_str(), NULL);
      path += L"\\daily-result.txt";
      HANDLE f = CreateFileFromAppW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, NULL);
      if (f == INVALID_HANDLE_VALUE)
      {
         RARCH_WARN("[Game Vault] Daily Challenge: result file could not be opened (%lu).\n", GetLastError());
         return;
      }
      DWORD w = 0;
      WriteFile(f, line, (DWORD)strlen(line), &w, NULL);
      CloseHandle(f);
   }
   catch (...)
   {
   }
}
