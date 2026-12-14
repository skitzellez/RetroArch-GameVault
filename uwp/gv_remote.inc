/* Copyright (c) 2026 Skitzelles - part of RetroArch for Game Vault (GPL-3.0, as RetroArch).
 * Remote play (included into uwp_main.cpp): Game Vault sends "remote=<port>.<token>" in the link when a phone
 * (Game Vault for Android, From Xbox) asked for this game. The picture goes to the phone and the phone's controller
 * comes back as player 1 (gvrp_host.cpp; hooks in gfx/drivers/d3d11.c before Present and in the XInput poll).
 * The phone pressing back twice closes the game as quitting does.
 */
#include "gvrp_host.h"
#include <mutex>
#include <vector>

static int s_remote_port;
static std::string s_remote_token;
static bool s_remote_started;

/* Log lines go to RetroArch's log and to "<LocalState>\remote_play.log" (this session only: RetroArch's own log is
 * on the games drive and is written again by the next start). The library logs from its own threads, and a log
 * call there ended RetroArch at the phone's quit (crash dumps of 1.22.2.67 and .68: an exception through the
 * extern "C" callback, which the compiler takes as never throwing). So the callback only queues the line; the main
 * loop writes the queue (GvRemoteFlush, every tick and at the end). */
static std::wstring s_remote_log_file;
static std::mutex s_remote_log_lock;
static std::vector<std::string> s_remote_log_queue;
static void GvRemoteLog(const char *line)
{
   try
   {
      std::lock_guard<std::mutex> l(s_remote_log_lock);
      if (s_remote_log_queue.size() < 200)
         s_remote_log_queue.push_back(std::to_string(GetTickCount64()) + " " + line);
   }
   catch (...)
   {
   }
}
static void GvRemoteFlush(void)
{
   static bool fresh = true;
   std::vector<std::string> lines;
   {
      std::lock_guard<std::mutex> l(s_remote_log_lock);
      lines.swap(s_remote_log_queue);
   }
   if (lines.empty())
      return;
   FILE *f = s_remote_log_file.empty() ? NULL : _wfopen(s_remote_log_file.c_str(), fresh ? L"w" : L"a");
   fresh = false;
   for (const std::string &line : lines)
   {
      RARCH_LOG("[Game Vault] %s\n", line.c_str() + line.find(' ') + 1);
      if (f)
         fprintf(f, "%s\n", line.c_str());
   }
   if (f)
      fclose(f);
}

/* "remote=<port>.<token>": a port of the home network range we use, a token of 32 hex characters */
static void GvRemoteArg(const std::wstring &value)
{
   std::string v = winrt::to_string(value);
   size_t dot = v.find('.');
   s_remote_port = 0;
   s_remote_token.clear();
   if (dot == std::string::npos || v.size() - dot - 1 != 32)
      return;
   int port = atoi(v.substr(0, dot).c_str());
   std::string token = v.substr(dot + 1);
   for (char c : token)
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
         return;
   if (port < 1024 || port > 65535)
      return;
   s_remote_port  = port;
   s_remote_token = token;
}

/* a line in remote_play.log, only in a session that streamed (how a quit ends: the phone's quit must open Game
 * Vault again) */
static bool s_remote_used;
static void GvRemoteNote(const char *line)
{
   if (s_remote_used)
   {
      GvRemoteLog(line);
      GvRemoteFlush();
   }
}

static void GvRemoteTick(void)
{
   if (!s_remote_started && s_remote_port)
   {
      s_remote_started = true;
      s_remote_used    = true;
      try
      {
         s_remote_log_file = std::wstring(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path()) +
                             L"\\remote_play.log";
      }
      catch (...)
      {
      }
      gvrp_set_log(GvRemoteLog);
      if (!gvrp_start(s_remote_port, s_remote_token.c_str()))
         RARCH_WARN("[Game Vault] Remote play: could not wait for the phone.\n");
   }
   static bool closing;
   /* the game did not load (RetroArch's menu with no core): nobody at the phone can do anything with that, and
    * Game Vault is closed, so the phone cannot ask again - back to Game Vault after 20 s (big games take a while to open) */
   static ULONGLONG no_game_since;
   if (s_remote_started && !closing)
   {
      if (runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY)
      {
         if (!no_game_since)
            no_game_since = GetTickCount64();
         else if (GetTickCount64() - no_game_since > 20000)
         {
            closing = true;
            GvRemoteLog("Remote play: the game did not start, back to Game Vault.");
            s_remote_port = 0;
            gvrp_stop();
            s_remote_started = false;
            command_event(CMD_EVENT_QUIT, NULL);
         }
      }
      else
         no_game_since = 0;
   }
   if (s_remote_started && !closing && gvrp_quit_requested())
   {
      closing = true;
      GvRemoteLog(gvrp_active() ? "Remote play: the phone closed the game." : "Remote play: no phone (gone or never came), closing the game.");
      s_remote_port = 0;
      /* the stream is closed here, then the way the menu's Quit goes (the resume point is dropped, launchOnExit
       * opens Game Vault). Opening Game Vault from here first (1.22.2.63) sent RetroArch to the background half
       * way through its quit, where it stayed and swallowed Game Vault's next start. */
      gvrp_stop();
      s_remote_started = false;
      GvRemoteLog("Remote play: stream closed, quitting.");
      command_event(CMD_EVENT_QUIT, NULL);
   }
   GvRemoteFlush();
}

static void GvRemoteStop(void)
{
   if (s_remote_started)
      gvrp_stop();
   s_remote_started = false;
   GvRemoteFlush();
}
