/* Copyright (c) 2026 Skitzelles - part of RetroArch for Game Vault (GPLv3 or later, as RetroArch).
 *
 * Cores over 256 MB from Game Vault's cores folder (MAME: 355 MB). The launcher in the package loads the cores on a
 * drive from memory, but reads no file over 256 MB, and a package only changes when the player installs a new one.
 * So this module loads the big ones itself, the same way: memory from VirtualAllocFromApp, relocations, imports,
 * page protection, unwind tables, thread storage (one of the package's TlsSlotCore DLLs), start-up.
 * The file is read straight into place, section by section: no second copy of it in memory.
 */
#include <windows.h>
#include <fileapifromapp.h>
#include <intrin.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include <mutex>

extern "C" void RARCH_LOG_gv_bigcore(const char *line);

namespace
{

struct BigCore
{
   std::wstring path;
   uint8_t *base;
};
std::mutex s_lock;
std::vector<BigCore> s_cores;

void Say(const std::string &s) { RARCH_LOG_gv_bigcore(s.c_str()); }

/* ---- thread storage: one core per slot DLL, up to four in one run ---- */
struct Tls
{
   HMODULE dll;
   ULONG index;
   SIZE_T size;
   const uint8_t *start;
   size_t raw, zero;
   PIMAGE_TLS_CALLBACK *callbacks;
   uint8_t *base;
   BOOL (WINAPI *entry)(HINSTANCE, DWORD, LPVOID);
};
Tls s_tls[4];
int s_tls_used = 0;

bool FillTeb(Tls &t, uint8_t *teb)
{
   __try
   {
      uint8_t **array = *(uint8_t***)(teb + 0x58);
      uint8_t *block  = array ? array[t.index] : nullptr;
      if (!block)
         return false;
      memcpy(block, t.start, t.raw);
      memset(block + t.raw, 0, t.zero);
      return true;
   }
   __except (EXCEPTION_EXECUTE_HANDLER)
   {
      return false;
   }
}

/* threads that were there before the core: Windows gave them a block of zeros */
void FillAllThreads(Tls &t)
{
   using NextThreadFn  = LONG (NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, HANDLE*);
   using QueryThreadFn = LONG (NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
   HMODULE nt = GetModuleHandleW(L"ntdll.dll");
   auto next  = nt ? (NextThreadFn)GetProcAddress(nt, "NtGetNextThread") : nullptr;
   auto query = nt ? (QueryThreadFn)GetProcAddress(nt, "NtQueryInformationThread") : nullptr;
   if (!next || !query)
      return;
   struct { LONG status; void *teb; void *id[2]; ULONG_PTR affinity; LONG priority, base_priority; } info;
   HANDLE h = nullptr, n = nullptr;
   while (next(GetCurrentProcess(), h, THREAD_QUERY_LIMITED_INFORMATION, 0, 0, &n) >= 0)
   {
      if (h)
         CloseHandle(h);
      h = n;
      if (query(h, 0, &info, sizeof(info), nullptr) >= 0 && info.teb)
         FillTeb(t, (uint8_t*)info.teb);
   }
   if (h)
      CloseHandle(h);
}

void OnThreadOf(Tls &t, DWORD reason)
{
   if (!t.base)
      return;
   if (reason == DLL_THREAD_ATTACH)
      FillTeb(t, (uint8_t*)NtCurrentTeb());
   if (t.callbacks)
      for (auto cb = t.callbacks; *cb; cb++)
         (*cb)(t.base, reason, nullptr);
   if (t.entry)
      t.entry((HINSTANCE)t.base, reason, nullptr);
}
template <int I> void NTAPI OnThread(DWORD reason) { OnThreadOf(s_tls[I], reason); }
void (NTAPI * const kOnThread[4])(DWORD) = { OnThread<0>, OnThread<1>, OnThread<2>, OnThread<3> };

/* A slot DLL of the package nobody uses yet. The launcher takes them from 1 up, this takes them from 4 down. */
Tls *TakeSlot()
{
   if (s_tls_used >= 4)
      return nullptr;
   for (int i = 4; i >= 1; i--)
   {
      std::wstring name = L"TlsSlotCore" + std::to_wstring(i) + L".dll";
      if (GetModuleHandleW(name.c_str()))
         continue;
      HMODULE dll = LoadPackagedLibrary(name.c_str(), 0);
      if (!dll)
         continue;
      auto index = (ULONG (*)())GetProcAddress(dll, "TlsSlotIndex");
      auto size  = (SIZE_T (*)())GetProcAddress(dll, "TlsSlotSize");
      auto hook  = (void (*)(void (NTAPI*)(DWORD)))GetProcAddress(dll, "TlsSlotHook");
      if (!index || !size || !hook || !size())
         continue;
      Tls &t  = s_tls[s_tls_used];
      t       = Tls{};
      t.dll   = dll;
      t.index = index();
      t.size  = size();
      hook(kOnThread[s_tls_used++]);
      return &t;
   }
   return nullptr;
}

/* ---- the file ---- */
bool ReadAt(HANDLE f, uint64_t at, void *to, size_t n)
{
   LARGE_INTEGER p;
   p.QuadPart = (LONGLONG)at;
   if (!SetFilePointerEx(f, p, nullptr, FILE_BEGIN))
      return false;
   uint8_t *out = (uint8_t*)to;
   while (n)
   {
      DWORD want = (DWORD)(n < (8u << 20) ? n : (8u << 20)), got = 0;
      if (!ReadFile(f, out, want, &got, nullptr) || !got)
         return false;
      out += got;
      n   -= got;
   }
   return true;
}

HMODULE FindModule(const char *name)
{
   std::wstring w;
   for (const char *p = name; *p; p++)
      w += (wchar_t)(unsigned char)*p;
   HMODULE h = GetModuleHandleW(w.c_str());
   if (!h)
      h = LoadPackagedLibrary(w.c_str(), 0);
   if (!h)
      h = LoadLibraryExW(w.c_str(), nullptr, 0);
   return h;
}

DWORD Protection(DWORD ch)
{
   const bool x = (ch & IMAGE_SCN_MEM_EXECUTE) != 0, r = (ch & IMAGE_SCN_MEM_READ) != 0,
              w = (ch & IMAGE_SCN_MEM_WRITE) != 0;
   if (x)
      return w ? PAGE_EXECUTE_READWRITE : (r ? PAGE_EXECUTE_READ : PAGE_EXECUTE);
   if (w)
      return PAGE_READWRITE;
   return r ? PAGE_READONLY : PAGE_NOACCESS;
}

/* mem = set once the memory is there, so a failed load can give it back */
bool Load(HANDLE f, uint8_t *&mem, bool &started, std::string &err)
{
   auto fail = [&](const std::string &e) { err = e; return false; };
   LARGE_INTEGER fs{};
   IMAGE_DOS_HEADER dos;
   IMAGE_NT_HEADERS64 head;
   if (!GetFileSizeEx(f, &fs) || !ReadAt(f, 0, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE
         || dos.e_lfanew <= 0 || !ReadAt(f, dos.e_lfanew, &head, sizeof(head)))
      return fail("not a DLL file");
   if (head.Signature != IMAGE_NT_SIGNATURE || head.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64
         || head.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || !(head.FileHeader.Characteristics & IMAGE_FILE_DLL))
      return fail("not an x64 DLL");
   const size_t size = head.OptionalHeader.SizeOfImage, headers = head.OptionalHeader.SizeOfHeaders;
   if (headers > size || headers > (uint64_t)fs.QuadPart
         || dos.e_lfanew + sizeof(head) + head.FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER) > headers)
      return fail("broken headers");
   mem = (uint8_t*)VirtualAllocFromApp(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
   if (!mem)
      return fail("no memory (" + std::to_string(size >> 20) + " MB), error " + std::to_string(GetLastError()));

   /* headers and sections, straight from the file */
   if (!ReadAt(f, 0, mem, headers))
      return fail("headers not read");
   auto nt  = (IMAGE_NT_HEADERS64*)(mem + dos.e_lfanew);
   auto sec = IMAGE_FIRST_SECTION(nt);
   for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
   {
      DWORD n = sec[i].SizeOfRawData;
      if (!n)
         continue;
      if (sec[i].Misc.VirtualSize && sec[i].Misc.VirtualSize < n)
         n = sec[i].Misc.VirtualSize;
      if ((uint64_t)sec[i].PointerToRawData + n > (uint64_t)fs.QuadPart || (uint64_t)sec[i].VirtualAddress + n > size)
         return fail("broken section");
      if (!ReadAt(f, sec[i].PointerToRawData, mem + sec[i].VirtualAddress, n))
         return fail("section not read, error " + std::to_string(GetLastError()));
   }

   /* relocations */
   const int64_t delta = (int64_t)((uintptr_t)mem - nt->OptionalHeader.ImageBase);
   auto &rd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
   if (delta && !rd.Size)
      return fail("the DLL has no relocations");
   if (delta)
   {
      uint8_t *p = mem + rd.VirtualAddress, *end = p + rd.Size;
      while (p < end)
      {
         auto blk = (IMAGE_BASE_RELOCATION*)p;
         if (blk->SizeOfBlock < sizeof(*blk))
            break;
         auto ent       = (WORD*)(blk + 1);
         const size_t n = (blk->SizeOfBlock - sizeof(*blk)) / sizeof(WORD);
         for (size_t i = 0; i < n; i++)
         {
            const int type = ent[i] >> 12, off = ent[i] & 0xfff;
            if (type == IMAGE_REL_BASED_DIR64)
               *(uint64_t*)(mem + blk->VirtualAddress + off) += delta;
            else if (type != IMAGE_REL_BASED_ABSOLUTE)
               return fail("unknown relocation " + std::to_string(type));
         }
         p += blk->SizeOfBlock;
      }
   }

   /* imports */
   auto &id = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
   if (id.Size)
      for (auto imp = (IMAGE_IMPORT_DESCRIPTOR*)(mem + id.VirtualAddress); imp->Name; imp++)
      {
         const char *dll = (const char*)(mem + imp->Name);
         HMODULE h       = FindModule(dll);
         if (!h)
            return fail(std::string("cannot load ") + dll + ", error " + std::to_string(GetLastError()));
         auto look = (IMAGE_THUNK_DATA64*)(mem + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
         auto iat  = (IMAGE_THUNK_DATA64*)(mem + imp->FirstThunk);
         for (; look->u1.AddressOfData; look++, iat++)
         {
            const bool ord   = IMAGE_SNAP_BY_ORDINAL64(look->u1.Ordinal);
            const char *name = ord ? MAKEINTRESOURCEA(IMAGE_ORDINAL64(look->u1.Ordinal))
                                   : ((IMAGE_IMPORT_BY_NAME*)(mem + look->u1.AddressOfData))->Name;
            FARPROC fn       = GetProcAddress(h, name);
            if (!fn)
               return fail(std::string("missing ") + dll + "!"
                     + (ord ? "#" + std::to_string(IMAGE_ORDINAL64(look->u1.Ordinal)) : std::string(name)));
            iat->u1.Function = (ULONGLONG)fn;
         }
      }

   /* page protection (the code can run from here on) */
   ULONG old;
   for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
   {
      const size_t n = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
      if (n && !VirtualProtectFromApp(mem + sec[i].VirtualAddress, n, Protection(sec[i].Characteristics), &old))
         return fail("page protection failed, error " + std::to_string(GetLastError()));
   }
   VirtualProtectFromApp(mem, headers, PAGE_READONLY, &old);
   FlushInstructionCache(GetCurrentProcess(), mem, size);

   /* thread storage: the slot is taken before anything is registered, so a failure up to here leaves nothing behind */
   auto &td   = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
   auto entry = nt->OptionalHeader.AddressOfEntryPoint
      ? (BOOL (WINAPI*)(HINSTANCE, DWORD, LPVOID))(mem + nt->OptionalHeader.AddressOfEntryPoint) : nullptr;
   Tls *t                      = nullptr;
   IMAGE_TLS_DIRECTORY64 *tdir = nullptr;
   if (td.Size)
   {
      tdir              = (IMAGE_TLS_DIRECTORY64*)(mem + td.VirtualAddress);
      const size_t raw  = (size_t)(tdir->EndAddressOfRawData - tdir->StartAddressOfRawData);
      const size_t need = raw + tdir->SizeOfZeroFill;
      t                 = TakeSlot();
      if (!t)
         return fail("no thread storage slot left in this package");
      if (need > t->size)
         return fail("needs " + std::to_string(need) + " bytes of thread storage, the slot has " + std::to_string(t->size));
      t->start     = (const uint8_t*)tdir->StartAddressOfRawData;
      t->raw       = raw;
      t->zero      = tdir->SizeOfZeroFill;
      t->callbacks = (PIMAGE_TLS_CALLBACK*)tdir->AddressOfCallBacks;
   }

   /* unwind tables: C++ exceptions inside the core */
   auto &ed = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
   if (ed.Size && !RtlAddFunctionTable((PRUNTIME_FUNCTION)(mem + ed.VirtualAddress),
            ed.Size / sizeof(RUNTIME_FUNCTION), (DWORD64)mem))
      return fail("unwind tables refused");

   started = true;   /* from here on the memory stays, whatever happens: Windows and other threads know about it */
   if (t)
   {
      *(ULONG*)tdir->AddressOfIndex = t->index;
      t->base                       = mem;
      FillTeb(*t, (uint8_t*)NtCurrentTeb());
      FillAllThreads(*t);
      if (t->callbacks)
         for (auto cb = t->callbacks; *cb; cb++)
            (*cb)(mem, DLL_PROCESS_ATTACH, nullptr);
   }
   if (entry && !entry((HINSTANCE)mem, DLL_PROCESS_ATTACH, nullptr))
      return fail("its start-up said no");
   if (t)
      t->entry = entry;
   return true;
}

}  // namespace

/* Is this one too big for the launcher? (its limit is "under 256 MB") */
extern "C" int gv_bigcore_wanted(const wchar_t *path)
{
   WIN32_FILE_ATTRIBUTE_DATA a;
   if (!GetFileAttributesExFromAppW(path, GetFileExInfoStandard, &a))
      return 0;
   return (((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow) >= (256ull << 20);
}

/* The core, in memory until RetroArch ends (loaded again = the same copy); null = it could not be loaded */
extern "C" void *gv_bigcore_load(const wchar_t *path)
{
   std::lock_guard<std::mutex> l(s_lock);
   for (auto &c : s_cores)
      if (!_wcsicmp(c.path.c_str(), path))
         return c.base;
   const ULONGLONG t0 = GetTickCount64();
   HANDLE f = CreateFile2FromAppW(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
   if (f == INVALID_HANDLE_VALUE)
   {
      Say("big core not opened, error " + std::to_string(GetLastError()));
      return nullptr;
   }
   uint8_t *mem = nullptr;
   bool started = false;
   std::string err;
   const bool ok = Load(f, mem, started, err);
   CloseHandle(f);
   if (!ok)
   {
      Say("big core not loaded: " + err);
      if (mem && !started)
         VirtualFree(mem, 0, MEM_RELEASE);
      /* remembered as failed: RetroArch asks for a core many times, and each try reads hundreds of MB */
      s_cores.push_back({ path, nullptr });
      return nullptr;
   }
   s_cores.push_back({ path, mem });
   Say("big core loaded in " + std::to_string(GetTickCount64() - t0) + " ms");
   return mem;
}

/* An export of a core loaded here; found = 0 when lib is not one of them */
extern "C" void *gv_bigcore_proc(void *lib, const char *name, int *found)
{
   std::lock_guard<std::mutex> l(s_lock);
   *found = 0;
   for (auto &c : s_cores)
   {
      if (!lib || c.base != lib)
         continue;
      *found  = 1;
      auto nt = (IMAGE_NT_HEADERS64*)(c.base + ((IMAGE_DOS_HEADER*)c.base)->e_lfanew);
      auto &d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
      if (!d.Size)
         return nullptr;
      auto ex    = (IMAGE_EXPORT_DIRECTORY*)(c.base + d.VirtualAddress);
      auto names = (DWORD*)(c.base + ex->AddressOfNames);
      auto ords  = (WORD*)(c.base + ex->AddressOfNameOrdinals);
      auto funcs = (DWORD*)(c.base + ex->AddressOfFunctions);
      for (DWORD i = 0; i < ex->NumberOfNames; i++)
         if (!strcmp((const char*)(c.base + names[i]), name))
            return c.base + funcs[ords[i]];
      return nullptr;
   }
   return nullptr;
}
