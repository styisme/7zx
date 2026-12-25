/* lang_en.c -- English string table (ASCII, safe on every OEM code page) */
#include "lang.h"

static const char *const en[S_COUNT] = {
  "7zx",
  "7zx - 7-Zip engine for Windows 95 .. 11",
  "MS Shell Dlg",

  "&File", "&Edit", "&View", "&Bookmarks", "&Tools", "&Help",

  "&Open...\tCtrl+O", "&Close", "E&xit",

  "Select &All\tCtrl+A", "Select &None", "&Invert Selection",
  "&Delete\tDel", "&Password...", "&Info...",

  "&Refresh\tF5", "Sort by &Name", "Sort by &Size", "Sort by &Date",

  "&Add Bookmark\tCtrl+B", "&Clear Bookmarks", "(no bookmarks)",

  "&Options...", "&About 7zx", "&Install Explorer menu",
  "&Remove Explorer menu",

  "Add", "Extract", "Test", "Copy", "Move", "Delete", "Info",

  "Archive:", "...", "Up", "\\",

  "Name", "Size", "Packed", "Modified", "Attributes", "CRC",

  "Ready", "object(s)", "selected", "items",
  "Extracting...", "Testing...", "Compressing...", "Deleting...",
  "Done", "Failed",

  "Open archive", "Create archive",
  "All archives (*.7z;*.zip;*.tar;*.gz;*.tgz;*.bz2;*.tbz;*.tbz2;*.xz;*.txz;*.lzma;*.iso;*.001;*.cpio;*.z)",
  "All files (*.*)",
  "Extract to folder", "Add a folder to the archive",
  "Copy to folder", "Move to folder",
  "Password", "Enter the password for this archive:",
  "OK", "Cancel", "Close",
  "Delete %s selected item(s)?",
  "The file already exists. Overwrite it?",
  "Cannot read the archive header (encrypted header, or unsupported method).",
  "No archive is open.",
  "Cannot open the file.",
  "Cannot create the file.",
  "This build cannot open that container.",

  "Options", "System", "7-Zip", "Folders", "Editor", "Settings", "Language",
  "Apply",
  "7zx is a self contained 7-Zip engine port. It runs from a single folder "
  "and keeps no service, driver or DLL behind.",
  "Read only: 7z, zip, tar, gzip, bzip2, xz, lzma, Zstandard, ISO, "
  "CAB (store/MSZIP/LZX), RAR 4.x, LHA/LZH (all methods), ar/.deb, cpio, .Z and .001 volumes. "
  "New archives are written as 7z. RAR5 compressed members, MSI, CHM, WIM, "
  "RPM and XAR are not included.",
  "Extraction writes next to the archive, into a folder named after it, "
  "unless a folder is picked for that job.",
  "Double click on a file extracts it to %TEMP% and opens it with the "
  "program registered for its type.",
  "Password used for the next operation (leave empty for none):",
  "Remember window position",
  "Interface language:",
  "Auto (follow the system)",
  "Simplified Chinese",
  "English",
  "File types associated with 7zx:",
  "Engine: 7-Zip 26.06",
  "Everything listed above opens directly; use 7-Zip itself for RAR5 m1..m5, MSI, "
  "CHM, WIM, RPM and XAR.",
  "The window is rebuilt after a language change.",

  "About 7zx",
  "7zx - a 7-Zip engine port for Windows 95 through Windows 11.\r\n"
  "Engine: 7-Zip 26.06 (Igor Pavlov).  This front end: MIT licence.\r\n"
  "Runs on Windows 95 / 98 / ME / NT4 / 2000 / XP / Vista / 7 / 8 / 10 / 11.",
  "Information",
  "Archive: %s\r\nItems: %s\r\nSize: %s bytes\r\nPacked: %s bytes\r\n\r\n"
  "Double click a name to open a folder or a file."
};

const char *const *lang_table(int zh)
{
  extern const char *const z7x_lang_zh[S_COUNT];
  return zh ? z7x_lang_zh : en;
}
