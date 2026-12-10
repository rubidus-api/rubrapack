# Changelog

All notable changes to this project will be documented in this file.

This project follows Keep a Changelog.

## [Unreleased]

## [0.69.0] - 2026-12-11

### Changed

- **Control characters from a package are shown as escapes.** A name or text inside a package that holds an escape or another control character is printed as `\x1b` (or `\u009b`) in messages, in `inspect`'s and `msix`'s listings and in `verify`'s summary, so that it cannot move the cursor, change the terminal's title or write to the clipboard. Exports (`inspect` of a table as IDT, `--summary`, `_ForceCodepage`, `--manifest`) are written as they are.
- **An MSIX's files together are held to the size limit,** not only one by one, before any of them is unpacked; `extract` reads them under `--limit-bytes`, so a lower limit also lowers the memory it takes. A ZIP entry that claims more than deflate can give from its bytes (over 1032 to 1) is refused before memory is taken for it.
- **`\u0000` and `\U00000000` in a source's strings are an error** (`RP1100`): a value cannot hold that character, and the rest of the value after it was lost.
- **The manual's web edition has new addresses:** `https://rubidus-api.github.io/rubrapack/en/manual/` and `.../ko/manual/`, with each language's home page at `.../en/` and `.../ko/` and a page at the root that opens your language. The old addresses still work: they lead to the new ones. Every page has the program's icon in its browser tab.
- **Timestamps over https: an answer cut off before the server closed TLS properly is refused** (it was taken as whole when it had no length). `Transfer-Encoding` is understood in any case and with spaces after it, a status that is not three digits is not HTTP, and a redirect to `//host/path` or to a relative path goes where it says; a redirect too long to follow is refused (it was cut short).

### Fixed

- **LZX cabinets with a 32 KiB window** decoded wrongly when a match ran past the end of a 32 KiB frame (other tools write such cabinets; rubrapack's own never did).
- **`extract` on Windows:** folders whose names differ only in case (`Docs` and `docs`) are extracted into one folder; the second stopped with an error.
- **Signing an MSI whose storage holds more than 4096 streams** works (it was refused).
- **An MSI is opened without a crash when memory runs out** while it is read.
- **Faster:** an MSIX of many files opens at once (20,000 files with long names took 16 seconds); an MSI of many tables opens at once (30,000 tables took one and a half seconds); unpacking deflate (MSIX, ZIP, MSZIP cabinets) is about three times as fast and LZX almost twice; a timestamp answer takes memory by its size, not 4 MiB each time.

## [0.68.0] - 2026-12-07

### Added

- **`rubrapack.exe` has an icon:** a parcel tied with a ribbon, in white on the dark red of the other Rubra programs. The home page shows it beside the name.

## [0.67.0] - 2026-12-03

### Added

- **A package installs, repairs, upgrades and is removed where a company's policy blocks the helper DLL** (it stopped with 1603 or an error box). What the helper does is then left out - the preflight, the details box, Save log, wiping at removal, the cleanup task - and the log says so. An installation that would be unsafe or wrong without it still stops, now with a message of its own in the dialogs' language: `guard = true` and `type = "qword"` (they can be removed). `build` and `lint` warn about these once, at the end, with every such place and its line (`RP1902`). Packages built before this do not change until they are built again.

### Changed

- **The details box and the finished page's box are in English in every language** (they were in the dialogs' language), so that a log reads the same wherever it comes from; the dialogs, the status line and the questions stay in the language chosen. The `Details.*` texts of a language pack are not used any more (a pack that has them still works). Packages are smaller by the labels' 49 languages.
- **The details box is in Segoe UI in every language**, as its lines are English: on a Korean, Japanese or Chinese page a path's backslashes are backslashes (they could come as currency signs), and a file name in another script still shows in that script's face.
- **The installer keeps its texts out of the property list.** The helper's messages are rows of a table of their own (`RpMsg`), and with up to eight dialog languages each language's dialog texts are in the actions that put them in place, not a property per language and text (a text longer than 255 characters stays a property). A package with Korean and English dialogs and the questions before files are replaced has about 120 properties instead of about 990, and the list of them that a verbose log prints at its end is that much shorter. What the dialogs and messages say and when they show does not change.

## [0.66.1] - 2026-12-01

### Changed

- **proven_c_lib v0.125.0** (was v0.119.3), the same results: its RSA, X25519, Ed25519 and AES-GCM are faster on recent processors. Packages are byte for byte those of 0.66.0, but for the x86 helper parts, which are compiled from the new sources.
- **The web edition's language switch** opens the same chapter in the other language (it opened that language's first page).

## [0.66.0] - 2026-11-30

### Added

- **`surrogate-host = true` on a `[file]`:** a DLL that Windows' COM surrogate (`dllhost.exe`) keeps loaded - a thumbnail handler after Explorer used it - no longer stops a silent upgrade or removal with 1603. A `dllhost.exe` that holds the DLL and no other file of the product is ended without a question; the user's programs are asked about as before. A DLL that serves a `[handler]` of kind `"thumbnail"` has it without the key. Requested by rubraview.

## [0.65.0] - 2026-11-30

### Changed

- **The progress page's details box looks like part of the page:** the page's own colour and no sunken edge. A white box with an edge looked laid over the page.
- **The Korean README is `README.ko.md`** (was `README-ko.md`), and this changelog is in the public repository.
- **The copyright line** names rubidus <rubidus@gmail.com> (was the account's name, rubidus-api). The license is unchanged (MIT).
- **The home page's pictures** are cropped to the window (most had a black edge), and the Korean page shows the progress page in Korean. Headings that only made sense beside their picture are reworded, and Release notes opens the changelog.

### Fixed

- **The published fonts' README** named the tool that builds the manual, in the web edition and in the manual's ZIPs.

## [0.64.0] - 2026-11-29

### Fixed

- **The manual's PDFs had every page number and running head on the binding side** (a left-hand page numbered at the right, a right-hand page at the left): the side is now chosen from the physical page. Measured on every page of both PDFs: the number now sits on the outer edge, opposite the wide binding margin.
- **The project page's download, PDF and ZIP links** pointed nowhere (they were left as unfilled fields in 0.63.0); they link the release's files.
- **The project page's settings** (theme, text width, layout) did nothing when pressed; they work.

### Changed

- **The project home page follows the workspace's common order**: the name and what rubrapack is, why it was made, its features with Windows 11 screenshots (the dialogs in English, Korean, Japanese and Arabic), notes, and the license - in the manual's design, English at the site's root and Korean beside it. Its command-line sessions are run with the release's own program while the page is built.

## [0.63.0] - 2026-11-28

### Added

- **A project page** at <https://rubidus-api.github.io/rubrapack/> (English and Korean) in place of the plain list of manuals: the installer's pages as Windows 11 draws them - in English, Korean, Japanese and Arabic - and a whole command-line session run with the release's own program while the page is built (writing the source, building, the error messages, the upgrade check, reproducible bytes, signing and verifying, MSIX from the same source), with the downloads and the manuals.

### Fixed

- **A Thai or Hindi file name in the progress page's details box of a Korean, Japanese or Chinese installer** shows its letters instead of empty squares (the name's letters get their script's face; Han, Kana and Hangul are left to Windows as before). The letters after such a name (".txt") and the lines after it keep the box's size (in a Korean box they came a little larger, already in 0.62.0).
- **The finished page's log box draws every script** of a file name - Hangul, Han, Kana, Thai, Devanagari, Arabic, Hebrew - in every language, and a backslash as a backslash (not a won or yen sign): it is in Nirmala UI, which with the fonts Windows links to it has them all; the language's own face left Devanagari as empty squares, which also pushed the line past the box's edge. A long line is broken where the box would cut it, measured as the box lays it out, so Japanese and Korean lines no longer break early or run past the edge.

## [0.62.0] - 2026-11-27

### Changed

- **Each release carries the manual per language as a PDF and as the web edition in a ZIP** (`rubrapack-manual-<version>-<lang>-html.zip`) to read offline; the manual's site holds the web edition only. The web edition's bar and settings follow the workspace's shared design: the menu button, a back button to where you just were, the text width (960 or fit the window) and the language in the menu panel; parts of the contents no longer leave their title alone at the bottom of a column.
- **proven_c_lib v0.119.3** (was v0.119.1): its text converters refuse overlapping buffers. rubrapack never passes any, and the helper parts were rebuilt with it.

### Fixed

- **The installer's texts were grey.** Every title, description and label of the dialog pages was drawn in the grey Windows uses for disabled text, and a label's access key (such as Install to:) could do nothing. They are drawn as normal text now.
- **Texts cut off in the installer pages**, found by photographing every page in Korean, English, Arabic, Japanese, Thai and German: the lower edge of feature descriptions and sizes (p, g, y), a page description longer than one line (it ended in "..." or lost its second line), the maintenance page's choices, the files-in-use text in four lines, and the label "Look in" on the old folder page. The disk space list showed its columns past its right edge with a sideways scroll bar; they now fit. On a right-to-left page a feature's size reads "18 KB" again, not "KB 18".
- **The buttons are wider** (Back, Next, Cancel and the others of the installer's pages), so the longer translations (Thai Back, German Finish, Japanese Disk usage, German Save log) no longer touch the focus frame.
- **The disk space list's column titles are in the language chosen** for the installer (they were always English). With several languages they come from the helper DLL once the language is settled, also when it is changed on the language page.
- **The finished page's box breaks long lines** to its width, between folders where it can, so a long path no longer runs past its right edge out of sight.
- **The progress page's details box uses the pages' text size** (9 points; it was 8).
- **While the installer asks whether to close programs, its own window waits**, as under any question box: the progress page's Cancel can no longer run beside the question.
- **At 150% display scale** a two-line page description (the error and out-of-disk pages in English and German) and the four-line files-in-use text lost the bottom of their last line. They have the room now; every page was photographed at 100% and 150% in six languages.
- **The progress page's details box can be reached with Tab** and scrolled from the keyboard.
- **rubrapack could write past the end of a list in memory** when one package had every kind of dialog table at once (every language, billboards, a combo box and a radio group on dialogs of its own); such a build could crash or write a broken package.

## [0.61.0] - 2026-11-26

### Changed

- **Browse on the install folder page opens Windows' own folder picker** - the window Explorer uses, with its address bar, folder tree, search and New folder, in the user's language - instead of the old browse page built from Windows Installer's controls. The product's folder name is added to the folder picked unless it already ends in it (`D:\Apps` gives `D:\Apps\Hello\`); the path goes through the same check as a typed one. Where the picker cannot be shown, the old page opens instead. Packages with the install folder page carry the helper DLL for it.
- **The manual has a new web edition and PDF layout.** The web edition has a top bar, a contents panel for each chapter, a search of the chapter and section headings, and reading settings (line width, theme, colours) kept in the browser; the PDFs have a cover, contents by part and framed code. Every page address and section link of the web edition stays as it was. The manual's sources are no longer in the repository: read it on the web (<https://rubidus-api.github.io/rubrapack/>) or in the PDFs attached to each release.

## [0.60.0] - 2026-11-20

### Changed

- **The Linux program is smaller** (about 220 KB): it leaves out the parts of the vendored library that nothing calls (each function and datum in a section of its own, unused ones dropped at the link). What it makes is byte for byte the same. The Windows program is built as before: there the same method made the file larger.
- **proven_c_lib v0.119.1** (was v0.114.1) is the vendored library. Its ChaCha random generator now erases its key as it goes, takes a new one after a fork and has SSE2/AVX2 paths. rubrapack seeds it from the system and uses it only for RSA blinding, so the packages are byte for byte those of 0.59.0 (678 outputs compared) and the Windows parts are unchanged; signing on Windows was run on an AVX2 CPU.

## [0.59.0] - 2026-11-14

### Changed

- **The feature page is a list of check boxes.** Each feature the user may choose has a box with its title, the size of its files at the right and its description below; a feature under another is indented and off while its parent's box is not ticked. A required feature's box is ticked and cannot be changed; a feature whose condition takes it away is not shown. Change, from an installed product, shows the same page with what is installed ticked. When the features do not fit on the page (more than about ten, or more than three levels), Windows Installer's feature tree is shown as before.
- **The finished pages show what was done.** The finished page, and the pages for a cancelled or failed installation, keep the progress page's lines in a box to scroll through before deciding whether to save the log (with `[ui] details`, the default).

### Fixed

- **The license could not be scrolled**, so a license longer than its box could not be read to the end: the box was not enabled.

## [0.58.0] - 2026-11-14

### Added

- **The ready page repeats what was chosen** before Install: the install folder, whether the product is installed for everyone on the computer or for the user alone, and - when there are features to choose - the features that will be installed (five by name, then how many more). The texts are `ReadyFolder`, `ReadyForAll`, `ReadyForMe` and `ReadyFeatures` in `[ui-text.*]`, in all 48 built-in languages (machine-written outside Korean, Japanese and Chinese: native review welcome). The list comes from the helper DLL, which such packages now always carry.

### Fixed

- **The preflight's questions and messages were cut** ("...") when they were long - the list of programs using the product's files, of folders left behind - and came in the user's language under pages in another. With a window to show it in, the question is now the helper DLL's own window, which grows to its text (past 60% of the screen it scrolls), in the language of the pages; the log keeps the text as before. It also takes the keyboard when it opens.
- **The progress page's status line cut its text's lower edge** (10 units high for a 9-point line); it has 14 now.
- **Install on the ready page went on while a disk lacked space**: the out-of-disk page was shown, and the installation started anyway. Install is refused until there is space.
- **proven_c_lib v0.114.1** (was v0.114.0) is the vendored library; packages are byte for byte the same.

## [0.57.0] - 2026-11-13

### Changed

- **proven_c_lib v0.114.0** (was v0.113.0) is the vendored library. Its floating-point formatting changed (printf's `%g` as `{:g}`); rubrapack formats no floating-point value, so packages, signatures, the Windows parts and everything it prints are byte for byte the same.

## [0.56.0] - 2026-11-12

### Fixed

- **setup.exe, elevated, could install a package swapped after its check.** The chain's packages are written to a folder of their own in %TEMP%, which only SYSTEM and Administrators can write; but the same user's unelevated programs can rename that folder (they may change %TEMP%), and put another package in its place between the check and the installation. Each package is now read back and checked again through a handle that setup.exe holds until the installations end, and that lets no one write, delete or rename the file - or rename its folder.
- **setup.exe /uninstall reported a partial removal as a success** when a later package asked for a restart (3010) after an earlier one had failed; the same for a patch removed from several products. The first failure stands now; a restart request never hides one.
- **setup.exe /lang cut a package's properties at 1,024 characters.** They are copied whole.
- **A dual package installed for all users (ALLUSERS=1) handled `[remove] upgrade = false`, the cleanup task and the taking back of earlier restart deletions as the installing user** - under UAC with the user's limited rights, so held files stayed and their deletion could not be queued. Those steps now run as SYSTEM when it is installed for all users, as they do for a per-machine package; installed per user, as before. Such packages' bytes change (their CustomAction and InstallExecuteSequence rows).
- **A removal rolled back after a held file's deletion was queued** (`[remove] upgrade = false`) left that deletion queued: the next restart deleted the file of a product still installed. The rollback now takes it back (and, per user, the cleanup task's note).
- **The rollback of a `type = "qword"` value deleted a value of another type** that was there before (a string, a DWORD). The value there before is kept with its type and put back as it was; one too large to keep stops the installation before anything changes.
- **`on = "uninstall"` let a package delete Windows' own keys through `Software\Wow6432Node\Microsoft\Windows...` and `Software\Policies\Microsoft\...`** (RP1316 now, with an empty part or a `\` at either end); the helper DLL checks the rule again before it deletes a key.
- **The cleanup task, running as SYSTEM, checked a file and then deleted it by its name**, so a folder above it that a user may change (below ProgramData) could be put elsewhere by a junction in between, and a file of another place deleted. It now opens the file once, checks through that handle that it is where its name says and that it is the same file, and deletes it through the handle; a file a link leads to is never taken.
- **The helper DLL and the cleanup task compared a path with a folder past the end of a shorter path** (a read past the string). They check the length first.
- **Adding an MSIX package (a chain's, or the Explorer menu's identity package) gave up after three minutes while Windows went on adding it.** It waits up to an hour, then cancels it and waits until it has stopped before it reports the failure.
- **setup.exe's package folder could be put elsewhere by a link** right after it was made: it is now held until the end and checked to be the folder made there (not a link; elevated, owned by Administrators).
- **A dual package installed for all users wrote its `type = "qword"` values as the installing user**, which under UAC cannot write HKLM: the installation failed. Those values are written as SYSTEM then.
- **The removal's check of what was left behind stopped quiet removals that should go through** (the removal preflight added in October 2026): a file `[remove] upgrade = false` removes, a `[copy]` of a file, and the product's own running service (which the removal stops itself) each counted as something "not installed with the product" or "a program using its files", and `/qn` ended with 1603. They no longer count.
- **The key rule of `on = "uninstall"` takes the dotless i (U+0131) and the long s (U+017F) as the letters they become in Windows' comparison**, so such a name cannot stand for a key of Windows' own; and the helper DLL applies it to every user's keys (`users = "all"`) too.

## [0.55.0] - 2026-11-11

### Changed

- **proven_c_lib v0.113.0** (was v0.112.1) is the vendored library. Its cryptography and certificates are now a library of their own (proven_crypto) and its compression another (proven_codec); rubrapack builds the same parts of it from their new places. Packages, signatures and the Windows parts are byte for byte the same.

## [0.54.0] - 2026-11-10

### Changed

- **The command line's texts are formatted by proven_c_lib**, translated ones too: the diagnostics, `lint`'s findings and the command line's own lines are written with a `{}` for each value instead of a printf `%s`, and the message engine renders each value with proven_c_lib. Every text comes out byte for byte as before, in English and in each of the 48 built-in languages, but for the two fixed below; a value that is missing shows as nothing where printf wrote `(null)`.
- **A language pack's command-line msgids are written with `{}`** (`msgid "cannot read '{}' ({})"`); translations are unchanged (`{1}`, `{-2}`, `{{`). A pack kept outside the program (`RUBRAPACK_LANG_DIR`, `lang/` beside the source or the program) written for 0.53.0 or earlier has `%s` in its msgids: those texts now come out in English until its msgids are rewritten (`%s`, `%zu`, `%u`, `%d`, `%.*s` and the like become `{}`, `%04X` becomes `{:04X}`, `%%` becomes `%`, a brace is doubled). Its installer texts are not affected.

### Fixed

- **A `[service]` whose file is not a program named it as `'(null)'`** (RP1315) when the file had no `source`; it names the file's ID.
- **A merge module's own source built as an MSIX was named `[module.(null)]`** (RP1605); it is `[module]`.

## [0.53.0] - 2026-11-10

### Changed

- **proven_c_lib v0.112.1** (was v0.107.2) is the vendored library, with its network library, whose TLS engine rubrapack uses; packages are byte for byte the same. A PKCS#12 file in BER is turned into DER by proven_c_lib too.
- **Keys, signatures and certificates are proven_c_lib's.** The private key of a key file, RSA and ECDSA signing, the checking of a signature or a certificate chain, X.509, DER, AES-CBC and PBKDF2 come from the vendored library instead of rubrapack's own copies. Signed packages and files are byte for byte the same.
- **The text rubrapack builds is formatted by proven_c_lib** (`proven_fmt_to`) instead of the C library's `snprintf`, in every place but the translated messages; packages, messages and everything the readers print are byte for byte the same.
- **RSA keys and signatures under 2048 bits are refused by `verify` too**, as they already were for signing.
- **The Windows parts use proven_c_lib**: the chain's setup program for SHA-256 (it no longer needs bcrypt.dll), and the custom-action DLL, the cleanup task, the MSIX launcher and the Explorer menu part for their UTF-16 text - comparing, searching, copying, splitting and reading numbers - and the UTF-8/UTF-16 conversions (the menu part is 62 KB smaller). A text that does not fit its buffer is refused, never cut or overflowed. A selection written to a list file (`list` items) that holds a path which is not valid UTF-16 is refused instead of written changed.
- **A certificate with a critical policy extension is accepted; one with name constraints is not.** rubrapack asks for no certificate policy, as Windows' code-signing check does not, and it does not apply name constraints.

### Removed

- rubrapack's own RSA, ECDSA, big-number, AES and PBKDF2 code, all now proven's.

### Fixed

- **A per-user package installed into a folder other than its default is removed and repaired in that folder again** (broken since 0.47.0). From 0.47.0 the files in the user's profile are keyed by `HKCU` values, which tell Windows nothing about where they are, so at removal Windows took the default folder (observed): the files stayed, an action running an installed program failed (error 1721), and a `[remove] recursive` wiped the default path instead; a repair resolves its folders the same way. The package now keeps each of its public folders (`INSTALLDIR` and the like) in `HKCU\Software\<manufacturer>\<name>\Folders` and finds it again when the installed product is removed, repaired or changed; a folder given on the command line still wins, and a new version still goes to its default folder unless one is given, as per-machine packages do. A product installed with 0.47.0 to 0.52.0 into another folder is not helped, nor is its removal by a new version's upgrade (the old product is removed by its own package): remove it first with `INSTALLDIR=<its folder>` on the command line.
- **The wipe at removal keeps a folder in which another installed per-user product has files** (`[remove] recursive`): the profile components' `HKCU` values now hold their folder, which the guard reads; it saw only files keyed by themselves before.
- **Removing a package installed into another product's folder** (a language pack in the product's folder) no longer stops at `/qn` (1603) because the product's files are "not installed with it": a folder another installed product has files in is not checked, and a file queued for deletion at the next restart is not counted.

## [0.52.0] - 2026-11-02

### Changed

- **Packages with many files and folders build, and are read, many times faster**, with the same bytes and messages as before. A check or a lookup that compared every file, folder or row with every other one now sorts once, or goes through an index or a map. CPU seconds before and after on this machine:
  - **4,000 files with long names in one folder:** an MSI took 123 seconds to build (the 8.3 short names were found by trying each number against every name) and takes 0.2.
  - **32,000 files:** an MSI build 19.6 to 4.1 seconds, an MSIX build 16.5 to 2.1; with 4,000 folders, 29.5 to 5.4 and 19.1 to 2.4.
  - **Reading a package of 32,000 files:** `new --from` 51 to 0.5 seconds; `inspect --files` 6.3 to 0.06.
  - **`patch` of two packages of 8,000 files:** 2.8 to 0.1 seconds.
- **proven_c_lib v0.107.2** (was v0.6.0) is the vendored library; the packages rubrapack writes are byte for byte the same. Its map now holds the sets of names and IDs above.
- **The hashes and the TLS client are proven_c_lib's.** SHA-1, SHA-256/384/512, MD5, HMAC and the wiping and constant-time comparison of secrets come from the vendored library instead of rubrapack's own copies (PBKDF2, which it does not have, is a loop over its HMAC). An `https` timestamp server is reached through proven's TLS 1.3 engine; rubrapack keeps its HTTP client, its limits, the trust options and the messages. Packages and signatures are byte for byte the same.
- **The text inside rubrapack is proven_c_lib's string view** (a pointer and a length) instead of C strings ended by a NUL: the package model built from a source (its 252 text fields), the source reader's values, keys and table names, and the strings of an MSI that is read. Comparisons and lengths go through proven's view functions; MSI string cells are made from the views without measuring them again; `new --from` takes each cell's text where the package holds it instead of copying it (81 places). C strings remain where the C library, the operating system or a message format needs one. Packages, messages and everything the readers print are byte for byte the same.
- **A timestamp server that asks for a client certificate, without requiring one, is now reached**: rubrapack answers with none, as TLS 1.3 allows, and goes on. It stopped there before. A server that requires one is still refused, with the same message.

### Removed

- rubrapack's own TLS 1.3 engine, AES-GCM, X25519, HKDF, ECDH, RSA-PSS verification, host-name matching, SHA-1/384/512 and MD5 code, all now proven's.

### Fixed

- **`new --from` crashed on a package whose Registry or CreateFolder table has no Component_ column** (a damaged or hand-made MSI): a missing column was handed on as a null text. A column a table lacks now reads as empty cells there too, as it does in the other readers.

## [0.51.0] - 2026-10-30

### Added

- **A file type's own icon in an MSIX:** `logo = "assets/doc.png"` on an `[assoc.*]` puts the picture into the package and the file type association, so Explorer shows files of that type with it instead of the application's logo. Files beside it named `.targetsize-16` ... `.targetsize-256` (and `_altform-unplated`) give Explorer's small and large icons their own pictures, `.scale-NNN` the larger ones; they go through resources.pri, which now knows target sizes and the unplated form as Windows' makepri writes them. An MSI built from the same source does not use `logo` (its icon stays `icon`). Requested by rubraview.

### Security

- **`verify` refuses bytes that a signature does not cover:** a signed PE file with data after its signature inside the certificate table (the CVE-2013-3900 kind, which Windows refuses only with its padding check on), a cabinet with data after its signature, and an MSI or MSIX whose signature stream goes on after the signature were reported as signed.
- **An MSIX with two files of one name** (also when the names differ only by case, in any script) **or with a path that leaves the package** (`..`, an empty part) is refused by every command, as Windows refuses it. `extract` compared names without case only for A-Z: two files such as `Ä.txt` and `ä.txt` were both written.
- **Every reader of a file someone else made takes its bytes through one bounds-checked view** (compound files, MSI tables and strings, summary information, cabinets, ZIP and MSIX packages and bundles, PNG and ICO images, PE files and .NET assemblies, the signatures of all of them, registry hives, setup programs, transforms, patches, merge modules, and the tables `inspect`, `extract`, `lint`, `new --from` and `diff` read): a check the reader lacks becomes a refusal, never a read outside the file. It found three reads outside what was read: an MSIX or ZIP whose local header gives a name running past the end of the file (the name was compared before anything knew it was inside); a `patch` whose base package lays out its Component table without ComponentId (read with the target's column number, past the base's table); and a merge module whose Directory table has no Directory_Parent column (read past its rows). Each is refused now - the ZIP with the message it had before, the patch as a component whose GUID changed, the module as a table whose columns differ from the package's. Table cells are taken through accessors that give an empty cell for a column a table does not have.
- **The release programs are hardened:** stack protector and the C library's checked copies on Linux and Windows, read-only relocations on Linux.

### Changed

- **The manual's reference is `reference.md` (on the web `reference.html`; the old `rpk.html` address forwards to it), and nothing names the source `.rpk` any more:** the manual, the help, the comments and the tests say `.toml`. A source is still read by whatever name it is given.
- **`new` always writes the name it is given with `.toml` added:** `new app` writes `app.toml`, `new app.txt` writes `app.txt.toml` and `new app.toml` writes `app.toml.toml` (also with `--from`, and for the file name asked). The questions come with `-i` (or `new` without a name); `new app.toml` asked them before. `build`, `lint` and `edit` read a source by any name.
- **An MSIX builds on every processor** (`--jobs N` to use fewer), with the same bytes as before: 4000 files, 192 MiB took 41 seconds and take 5 on 16 threads.
- **MSZIP and MSIX compression is about 1.4 times faster on each processor** (an MSI with `--jobs 1`: 47 to 34 seconds for the same 192 MiB), with the same bytes as before.

### Fixed

- **A damaged summary information stream could make `inspect`, `lint` and the other readers read past its end:** a section that claimed to be shorter than its own header was taken as valid. It is refused now.
- **`inspect --files` on a damaged MSI** could free memory it had never set up (a broken folder chain), or go on with tables it had not read. It now says which table it cannot read (`table 'File' is unreadable`) instead of ending with exit code 3 and no message.
- **`lint --previous`** read a cell that was not there when the previous package's Component or Registry table lacked a standard column.
- **A merge module carried into an MSIX** (`[module]` with an `.msm`) whose File, Component, Directory or Registry table lacked a standard column was read out of bounds; it is refused with what is missing.
- **A BER document** (PKCS#12, a timestamp answer) with a constructed OCTET STRING over the size limit was taken as read without its length being known; it is refused.

## [0.50.0] - 2026-10-28

### Added

- **One winget manifest for several MSIs.** `build --winget DIR` of an MSI built for another architecture (same `[winget] identifier` and version) adds its installer to the installer file already in `DIR`, replacing the entry of its own architecture; each MSI's entry carries its own Scope, ProductCode and UpgradeCode. Before, the second build wrote over the first and the manifests were merged by hand.

### Changed

- **One usage line per command.** `rubrapack help <command>` and the command's own usage error print the same line, which now lists every option the command takes: `build` names `--jobs`, `--timestamp`, `--unsigned-test`, `--msix-compress`, a setup program output and every key option; `sign` and `verify` name `.cab` files; `extract` and `inspect` MSIX packages and setup programs; `lint` an MSIX and `--nfc`.
- **`rubrapack help` lists the commands in groups:** building and checking, signing, looking inside, updates, sources, and the Windows helpers.
- **The "no --timestamp" warning of a build names the package being built**, not the first cabinet or catalog signed for it.
- **Building rubrapack:** a `nob` older than the `nob.c` beside it stops with the command that rebuilds it, instead of a link error or a build that leaves out a newer source file.

### Fixed

- **`rubrapack help build` was cut off** before its last options.
- **rubrapack's command-line sources compile with clang for Windows** (llvm-mingw): two helper functions were named like the C library's `dup`.

## [0.49.0] - 2026-10-28

### Added

- **Shared Win32 assemblies.** `assembly = "win32"` without `assembly-for` installs the assembly into the side-by-side store (WinSxS) for every program whose manifest names it. `build --key` writes the signed catalog Windows requires (`<name>.cat` beside the manifest, as makecat and signtool make it) with the key whose public key token the manifest names - RSA, 2048 bits or more, not necessarily trusted; a manifest without `publicKeyToken`, or naming another key's, is refused with the key's own token in the message.
- **Assemblies.** `[file.ID] assembly = "dotnet"` installs a .NET assembly into the global assembly cache (or, with `assembly-for = "file:<program>"`, privately), its identity read from its own metadata; `assembly = "win32"` with `manifest = "file:<ID>"` installs a Win32 assembly privately for a program, named by its manifest.
- **Signed external cabinets.** `build --key` of a package with `cab = "external"` signs each cabinet as Windows' signtool does (byte for byte) and lists it in `MsiDigitalSignature` with its certificate in `MsiDigitalCertificate`, so Windows Installer refuses a cabinet that was changed, swapped for an unsigned one or signed by someone else. `sign` and `verify` take a `.cab` too.
- **Patches from packages with external or uncompressed files.** `rubrapack patch` reads each package's files where the package keeps them - embedded cabinets, cabinets beside it (`cab = "external"`) or the source folders of an uncompressed package such as an administrative image - instead of refusing all but embedded cabinets.
- **`rubrapack installed`.** On Windows, `rubrapack installed <{upgrade code}|package family name>` says what is installed: the products of that upgrade code (product code, version, name) or the app packages of that family, exit 0, or exit 1 when there are none.
- **Patches and MSIX packages in a chain.** A `[chain-package]` source may be an `.msp` (applied to its installed products, taken off at `/uninstall`) or an `.msix` / `.msixbundle` (added through Windows' package manager - for every user when the chain is elevated - and removed at `/uninstall`) beside the MSI packages.
- **`rubrapack try`.** Writes a Windows Sandbox configuration (`.wsb`) that installs the MSI or MSIX in a fresh, disposable Windows: the package's folder shared read-only, the install run at logon, networking off unless `--network`.
- **Shared package containers.** `rubrapack container <name> <package>... -o <out.xml>` writes the definition `Add-AppSharedPackageContainer` deploys: MSIX packages, by the family names their identities give (or as given), that run in one container.
- **winget manifests.** `build ... --winget DIR` writes the Windows Package Manager manifest (schema 1.12.0: version, installer and locale files) of the `.msi`, `.msix` or `.msixbundle` just built, from the source's `[winget]` table (identifier, installer URL, license, short description, and optional URLs, moniker and tags) and what the package itself says, read back from the file: its SHA-256, ProductCode and UpgradeCode, or PackageFamilyName and signature hash.
- **External-location packages keep their own logos.** An MSIX with `external-location = true` and logos of its own now carries them, as it does the default ones.
- **A GitHub Actions example.** Tutorial chapter 19 has a whole workflow that builds, signs and verifies the MSI and the MSIX bundle on a Linux runner when a version tag is pushed.
- **`rubrapack diff a.msi b.msi`.** What differs between two packages, one line each: rows inserted, deleted and updated (with old and new values), tables added, dropped or with other columns, and the summary information; nothing when they are the same.
- **The Package Support Framework.** `[msix-psf]` names a folder of PSF files (from Microsoft's `Microsoft.PackageSupportFramework` NuGet package) and a `config.json`; both go to the MSIX's root and every entry of the application starts `PsfLauncher64.exe` (`PsfLauncher32.exe` for x86, or `launcher = "..."`), which applies the fixups and starts the program. `config.json` is copied as it is and must name each application in `"applications"`. Not with `[env.*]` or `external-location`.
- **Flat bundles.** `--flat` with a `.msixbundle` output keeps the packages out of the bundle: the bundle holds only a manifest naming them (as `MakeAppx bundle /fb` writes it) and each package is written beside it, so a later version can ship only the packages that changed. With `--key` the bundle and every package are signed. `inspect`, `lint`, `sign` and `verify` read flat bundles.
- **LZX on several processors.** The cabinet folders of an LZX package (one per 2 GiB of files) are compressed side by side; the bytes are the same as on one processor.
- **Store upload files.** An output ending in `.msixupload` is what the Microsoft Store's Partner Center takes: the bundle (as `-o .msixbundle` builds it) in a ZIP, with an `.appxsym` of public symbols for each architecture that `[msix] symbols = ["bin/$(ARCH)/app.pdb"]` names.
- **Package identity for a program installed elsewhere.** `[msix] external-location = true` builds a package with an external location (a "sparse" package): only the manifest and its default logos, `uap10:AllowExternalContent`, the application running as a medium-integrity desktop program. The program's own installer puts the files in a folder and registers the package with `Add-AppxPackage -ExternalLocation`; the aliases, extensions and other `[msix-extension.*]` declarations then work for it. Windows 10 2004 or later; not with `framework`, `main-package` or `[env.*]`.
- **Framework packages.** `[msix] framework = true` builds an MSIX that other packages depend on through their `[msix-dependency.*]`: shared files in its own folder, `Framework` in the manifest, and - as Windows requires - no applications, capabilities or dependencies of its own (`RP1617`). Windows 11 installs such a framework and lets an application that names it install after it.
- **MSIX contracts: app extensions, app services, the Share window and AutoPlay.** `[msix-extension.ID]` takes five more kinds, written into an MSIX only: `app-extension` (a plug-in of a named category, with its `extension-id` and a `public-folder` a host may read) and `app-extension-host` (the categories the application loads, `names`); `app-service` (a service other apps call by `name`, served by the activatable class its `entry-point` names; `multiple-instances`); `share-target` (the application in Windows' Share window for some file `types` and/or data `formats`; one per application, Windows 10 2004 or later); and `autoplay` (an `action` in the AutoPlay choices for `content-events` such as a camera card, and `device-events` handled by a COM `class`; on a content event `args` apply only without a `class`). Windows 11 adds such a package and registers its extension and AutoPlay handler. rubrapack writes the declarations; what each does when called is the program's own code.
- **Several instances of one product on a computer.** `[package] instances = N` (at least 2) embeds N-1 *instance transforms* (`Instance1` .. `Instance(N-1)`) in the package; install one with `msiexec /i pkg.msi MSINEWINSTANCE=1 TRANSFORMS=:InstanceK`. Each instance has its own ProductCode, its own name (`<Name> (instance K)`), its own component GUIDs (Windows Installer forbids two products in one place sharing components) and its own top folder and its own upgrade code (derived from the package's and K), so instances neither refuse nor remove each other and a later version of instance K upgrades instance K alone. A per-machine package only; not combined with `[menu.*]`. `rubrapack inspect <pkg> --transform Instance1` lists an embedded transform.
- **An author's own installer UI.** `[ui] embedded = "ui.dll"` carries a UI-handler DLL (exporting `InitializeEmbeddedUI`, `EmbeddedUIHandler`, `ShutdownEmbeddedUI`) in the package's MsiEmbeddedUI table; Windows runs it for the interactive installation in place of rubrapack's dialogs, so it may be given with `ui = "none"`. It is bypassed for a silent install (`/qn`) and inside a chain (where `setup.exe` drives the UI). MSI only; an MSIX refuses it (`RP1605`).
- **List and picture controls on an author's page.** `[dialog-control.ID] type = "listbox"` is a list the user picks one of `values` from (like `radio` and `combo`), written to the ListBox table. `type = "bitmap"` shows a picture from a `.bmp` named by `image` (Windows Installer shows BMP only, as the banner does), carried in the Binary table and stretched to the control's rectangle; it has no property and the Tab key skips it.
- **Billboards on the progress page.** `[billboard.ID]` shows a `.bmp` (`image`) while its `feature`'s files install, cycling several in `order`; it becomes a Billboard and BBControl row with the picture in the Binary table, and the progress page gains a Billboard control. MSI only; an MSIX refuses it (`RP1605`).
- **An advertised (install-on-demand) shortcut.** `[shortcut.ID] advertise = true` points the shortcut at its target file's feature: Windows installs that feature the first time the shortcut is used and repairs it if files are missing. It needs an `icon` (shown before the feature is installed) and is not combined with `when`. A feature carries `advertise = "disallow"` to keep it from being advertised (an advertised shortcut to it is then refused). Advertised shortcuts are for an MSI; an MSIX installs the whole package, so `advertise` is refused there.
- **Run a program or a DLL during the installation.** A single `[action.ID]` places one Windows Installer custom action: `run = "file:ID"` (an installed program, with `args`), `dll = "file:ID"` + `entry` (a function of an installed DLL), or `binary = "..."` + `entry` (a DLL carried in the package). `phase` is `immediate` (the default), `deferred`, `commit` or `rollback`; a deferred, commit or rollback action takes `data` (read back as the custom-action data) and may run `as = "system"`; `ignore-exit = true` passes over a program's failure. The place in the sequence is `before` or `after` a standard action rubrapack lays down, or an explicit `sequence`. A do/undo `[action]` pair is unchanged; the single form refuses the pair's keys and the reverse. An immediate action that runs a file of the package goes after InstallFinalize unless placed (earlier, a first installation does not have the file yet: `RP1313` warns) and, without a `when`, is left out of a removal. Two actions on the same sequence number, or a deferred action that runs an installed file before `InstallFiles`, are refused when built.
- **Move or copy a file already on the computer.** `[move.ID]` with `name` (the source, wildcards allowed), `new-name`, source and destination folders, and the component it belongs to (a `feature`, or `with = "file:ID"`) becomes a MoveFile row.
- **ODBC drivers and data sources.** `[odbc-driver.ID]` (its `file`, optional `setup-file`, `attributes`) and `[odbc-source.ID]` (`driver` an `[odbc-driver]` or a `driver-name`, `registration = "machine"` or `"user"`, `attributes`) write the ODBCDriver / ODBCDataSource / ODBCAttribute / ODBCSourceAttribute tables.
- **Published components and isolated shared DLLs.** `[publish.ID]` (`qualifier`, `category` a GUID, `data`) writes a PublishComponent row; `[file.ID] isolate-for = "file:ID"` (the application exe) writes an IsolatedComponent row for a shared DLL installed beside another program.
- **A logo for Installed apps.** `[arp] logo = "...png"` sets the picture Windows shows for the product (a non-interlaced 8-bit RGB/RGBA PNG, at most 1024 pixels); an MSIX identity package takes its logos from it, or from the largest image of the `[arp]` icon. The picture is fitted and centred.
- **A report when a repair or an upgrade fails and rolls back.** A package with `[action]`s writes, from the rollback as the installing user, a `<product> setup report <date> <time>.txt` on the Desktop (else Downloads) naming what was found on the way back.
- **setup.exe says when Windows must restart.** When a package of a chain ends with 3010, the last message adds "Restart Windows to complete the changes." (`Setup.Restart` in the language packs); the exit code stays 3010 and nothing restarts Windows.
- **`setup.exe --lang <code>`** picks the language of a chained installation's windows and passes `RPLANGUAGE` down the chain; the helper's and setup.exe's own windows are mirrored right-to-left for a right-to-left language.

### Changed

- **One copy of the small string helpers.** The ASCII case-insensitive comparisons, the "is this all ASCII" test and the "string in this list" check were reimplemented a dozen times across the code; they now live once in `include/rubrapack/str.h`, written in proven's view terms (over `proven_u8str_view_from_cstr` / `_slice` / the case-sensitive view operations proven already provides), and the string-cell constructor the MSI writers each re-declared is one inline in `msi.h`. No behaviour change (own code only where proven has no equivalent - proven has no ASCII case folding).

### Fixed

- **An MSI into a folder that is not there said nothing.** `build -o missing/app.msi` ended with exit code 3 and no message; it now says it cannot write the file.
- **`sign` of a package with external cabinets now points at `build --key`**, the way to sign the cabinets too, before embedded cabinets and `--allow-unsigned-cabs` (`RP0011`).
- **The "no --timestamp" warning is said once a build**, not once for each signed cabinet and again for the package.
- **The Serbian pack is in Latin script throughout:** 28 messages added since the pack was made Latin were in Cyrillic.
- **A removal with rollback turned off still wipes.** Each commit custom action (the settings-wipe actions) has a deferred twin `<name>NR`, without the commit flag, run only when rollback is disabled; a dual package installed for all users wipes its machine part as SYSTEM.

## [0.48.0] - 2026-10-17

### Added

- **An installer can look for the same program installed another way.** `[other-copy.ID]` names an app package (`msix` and `publisher`, as Partner Center gives them) or another installer's `upgrade-code`. Before a first installation the preflight looks for it - the app package registered for the installing user, or an installed product of that upgrade code - and with `action = "warn"` (the default) asks whether to install anyway (No stops; without a window it goes on and logs it), with `"refuse"` says so and stops (1603). `message` / `message-xx` replace the default texts. MSI only; an MSIX build leaves it out (plan 2026-10-17-menu-list-and-hide).
- **A right-click on hundreds of files.** `[menu.*] list = "--paths-from=%L"`: when the selected paths do not fit a command line (about 32,000 characters), the Windows 11 menu part writes them to a file in the user's temporary folder (UTF-8, one a line) and puts `list` where `%*` was, `%L` being that file; the program deletes it. The menu part no longer stops at 64 selected items for `multi = "one"`.
- **A menu item that steps aside.** `[menu.*] hide-when = "HKCU\\Software\\...\\Value"`: while that registry value exists the Windows 11 item (a sub-menu with its items) is hidden - for two copies of one program on one computer.
  - Checked on Windows 11 (26200, Korean): 17 checks - an MSIX's item with two files on the command line and 400 long paths in a list file; `hide-when` hiding and showing again; an MSI with `[other-copy]`: nothing found, the MSIX there (`/qn` warn installs and logs, `/qn` refuse 1603, the Korean question - No 1602, Yes installs), another MSI there (the author's Korean message, `/qn` refuse 1603). The pictures were looked at.
- **A removal can wipe every user's settings, after asking.** `users = "all"` on a `[remove]` with `recursive = true` in AppData or LocalAppData, or on an `HKCU` key with `on = "uninstall"`, in a per-machine package: before the removal starts, the other users of the computer who may have that folder or key are listed and the remover is asked - Yes deletes theirs too, No (the default) only the remover's, Cancel stops; Installed apps' Uninstall asks as well. Without a window (`/qn`) only the remover's go, unless `RPPURGEUSERS=all`. SYSTEM does it last, as the rest of the wiping: each other user's registry (loaded for the while when the user is logged off), no link followed; a user who installed the product for themselves, or whose AppData points outside the profile, is skipped. Elsewhere, and in a `user` or `dual` package, it is refused (`RP1316`).
  - Checked on Windows 11 (26200, Korean): the administrator removing, the standard account as the other user: `/qn` keeps theirs, the question in Korean names them (No keeps, Yes deletes their folder and key), a junction in their folder and their folder as a junction leave the targets whole, AppData set outside the profile deletes nothing; Microsoft's ICE rules over 63 packages.

### Fixed

- **A Windows 11 menu item whose ID has an underscore is refused when it is built.** The ID of a `[menu.*]` item (not in a sub-menu) and the `verb` of an `[msix-extension]` context menu become a verb's Id in the package manifest, which Windows takes as letters and digits only: such an MSIX could not be installed (0x80080204), and an MSI's menu package was not registered. Now `RP1316` says so (or `windows11 = false` for a `[menu.*]` item). The manual notes that the items are listed in the order of their IDs.
  - Checked on Windows 11 (26200, Korean): Rubraview's Store package with seven `[menu.*]` items: with `M1_Open` Windows refused the package; with `M1Open` it was added, the seven classes were in the packaged COM catalog, and under the product's one entry each kind of file showed its own items in Korean, in the IDs' order (a picture Open, New window, Only, Add, Convert, Print; an archive Open, New window, Browse; two archives no Browse, `multi = "single"`); Open on two pictures started the program once with both paths; removal left no class. The pictures were looked at.

- **A package whose `[search]` entries are all registry searches installs again.** Windows Installer looks every search up in the Signature table, which such a package did not have: the installation stopped with error 2228 (1603). Packages with a file or folder search were not affected.
  - Checked on Windows 11 (26200, Korean): a registry search's value in an eight-language welcome text.

- **An older package started over a newer one refuses in the dialogs' language.** "The same or a newer version is already installed" (and `refuse-upgrade-below`'s message) came in the package's own language whatever language the dialogs used; now each dialog language gets it in its own (an author's `downgrade-message` stays as written).
- **Files in use in a right-to-left language.** The dialog that lists the programs holding files had no mirrored form: with Arabic, Hebrew, Persian or Urdu it showed left to right. It now holds both, as the finished pages do, and Enter presses the mirrored default button there and on the finished pages. Its Retry button is wider (Arabic's text touched Continue).
  - Checked on Windows 11 (26200, Korean): an Arabic upgrade with a program holding a file, and an older Arabic package refused over a newer one; the pictures were looked at.
- **Two diagnostics no longer mix in English.** "did you mean ..." after an unknown key or table, and "dir ID" / "Windows name" in `RP1404`, came in English inside a translated message; they are whole messages in every pack now.

## [0.47.0] - 2026-10-16

### Added

- **Every built-in language in one package, on a language page grouped by region.** `[ui] languages` takes up to 63 languages besides English - all 48 packs fit (was seven). With eight or more, the texts are rows of a table (`RpText`) that the helper DLL's RpLangApply puts in place - when the installation starts (it also picks the user's language) and when a language is chosen - instead of one action per text per language, so the package is smaller for it (English and eight: 389,120 bytes, English and seven the old way: 458,752). With more than twelve the language page shows the regions on the left (East Asia, Southeast Asia, South Asia, Central Asia and the Caucasus, Middle East, Western and Southern Europe, Northern Europe and the Baltics, Central and Eastern Europe, Other) and the chosen region's languages on the right, opening on the language picked for the user. A pack names its region with the new header `X-Rubrapack-Group`; the region names are in every pack (`LangGroup1`-`LangGroup9`). `languages = "all"` takes every built-in pack, region by region with the widely used first (`ko ja zh zh_TW`, then `en de fr es it ...`); "all" inside an array is an error (`RP1316`). Seven or fewer languages are unchanged.
- **Files in the user's profile pass Windows' installer rules.** A file, empty folder, INI value or `[remove]` in the user's profile (`AppData`, `LocalAppData`, the Start menu, the desktop - in any scope, a per-machine package's desktop file too) is now keyed by a value under `HKCU\Software\<manufacturer>\<name>\Components`, as shortcuts already were, and the profile folders are removed at removal when empty - Microsoft's ICE38 and ICE64 no longer report these packages. Those components get new GUIDs: from a package built by 0.46.0 or earlier the upgrade is a major upgrade (as rubrapack builds them; a patch is refused). A profile file with `component-guid` keeps the old form with a warning, and a `dual` package with files in `AppData` gets one too (`RP1320`).
  - Checked on Windows 11 (26200, Korean) as a standard user: a 0.46.0 per-user package upgraded to the new form, a deleted file repaired, and nothing left after removal; Microsoft's ICE rules over 62 packages.
- **Button texts that fit.** Three translated button texts were wider than their buttons and wrapped: Greek Install, Tamil Retry and Thai Remove are shorter now.
  - Checked on Windows 11 (26200, Korean): with eight (Korean chosen by itself, Arabic picked on the page, `RPLANGUAGE=de`, an unknown code gives English, `/qb RPLANGUAGE=ja`) and with all 48 (the page in Korean on East Asia, switching to Middle East and installing in Arabic, the English and the mirrored Arabic page, Tamil through the installation, `/qn RPLANGUAGE=ta`); the pictures were looked at. Microsoft's ICE rules report nothing for the eight-language package apart from the right-to-left twins' known ICE45.

### Fixed

- **The folder dialog's Up and New folder buttons are wide enough for every language.** They were narrower than the English text already (25 and 30 dialog units); 73 translations were cut or wrapped. Now 62 and 88 units, the folder list beside them narrower; every button text of every language is checked against its button.
  - Checked on Windows 11 (26200, Korean): Windows Installer's preview of the dialog with the English texts and with the widest translations; the pictures were looked at.
- **A dialog text that names a property a `[search]` fills shows the found value with eight or more languages.** The texts were put in place before the search ran (seven or fewer languages were not affected); they are put in place again after it.
- **An empty `[folder]` in the product's folder no longer stops a quiet removal.** The check for what was not installed with the product took the folder for something the user had added, and `msiexec /x ... /qn` ended with 1603 unless `RPEXTRA` was given.
- **A file name in another script shows in the details box in its own script's face.** Korean, Chinese, Japanese, Indic or Thai letters in a box of any other language - Persian, Arabic, Hebrew and Urdu included, where such a name was empty squares in 0.46.0 - are drawn in Malgun Gothic, Yu Gothic UI, Microsoft YaHei UI or JhengHei UI (Chinese characters alone: by Windows' display language), Nirmala UI or Leelawadee UI; the rest of the line keeps the box's face and backslashes.
  - Checked on Windows 11 (26200, Korean): with names in Hangul, Kana, Han alone and Devanagari - fa, he, ur, ca, bn, kk, and fa as an x86 package; the pictures were looked at. Chinese, Japanese and Korean boxes are unchanged.

## [0.46.0] - 2026-10-15

### Added

- **Ten more languages come with rubrapack: Persian (`fa`), Urdu (`ur`), Catalan (`ca`), Basque (`eu`), Galician (`gl`), Bengali (`bn`), Tamil (`ta`), Kazakh (`kk`), Uzbek in Latin script (`uz`) and Azerbaijani in Latin script (`az`)** - 48 built-in packs in all, each complete (command line and installers). Persian and Urdu pages are mirrored, right to left; Bengali and Tamil use Nirmala UI. All 48 packs pass GNU gettext's `msgfmt -c`.
  - Checked on Windows 11 (26200, Korean): each of the ten installed through all its pages (exit 0); the pictures were looked at.

### Changed

- **Every pack was reviewed again.** Automatic checks over all 48 (placeholders, braces, line ends, installer fields and line breaks, untranslated or English text, letters of another script, Persian/Urdu against Arabic letter forms) found nothing to fix; reading found these:
  - Traditional Chinese (`zh_TW`) now uses Taiwan's Windows terms instead of mainland words in traditional characters (授權合約, 登錄, 變更, 位元組, 命令列, 連接埠, 結束, 新增資料夾, 重設 and others; 262 lines).
  - A Ukrainian and a Hungarian sentence read naturally.
  - **Buttons whose text did not fit** - measured on Windows with each pack's own face - got shorter labels in 30 packs (Tamil and Bengali Back/Next/Install, "Retry" in many languages, "Disk usage", the folder-warning buttons, and others); the Tamil and Bengali pages were checked again on Windows 11.
- **The details box keeps its own face for every language but Chinese, Japanese and Korean.** A Korean file name in, say, a Catalan or Bengali box used to pull the lines after it into the system's Korean face (won signs for backslashes, Bengali letters falling apart, seen on Windows 11); now the name is drawn by Windows' font linking and the rest of the box stays as it was. Kazakh and Azerbaijani letters, outside their code pages, stay in the box's face as Vietnamese did.

### Good to know

- In a right-to-left box (`ar`, `he`, `fa`, `ur`) a Korean, Chinese or Japanese file name shows as empty squares; the rest of the line is right.
- The new translations were made after Windows' own installer vocabulary, not by native translators; a correction needs only the `.po` file.
- Installer logging stays verbose (the details box and "Save log" need it).

## [0.45.0] - 2026-10-15

### Added

- **Sixteen more languages come with rubrapack: Greek (`el`), Vietnamese (`vi`), Thai (`th`), Indonesian (`id`), Malay (`ms`), Bulgarian (`bg`), Croatian (`hr`), Slovak (`sk`), Slovenian (`sl`), Serbian in Latin script (`sr`), Estonian (`et`), Latvian (`lv`), Lithuanian (`lt`), Arabic (`ar`), Hebrew (`he`) and Hindi (`hi`)** - 38 built-in packs in all, each complete (command line and installers). All pass GNU gettext's `msgfmt -c`.
- **Right-to-left languages.** A pack header `X-Rubrapack-Direction: rtl` (set in `ar` and `he`) makes the installer's pages mirrored while that language is chosen: the package carries every dialog a second time, mirrored (`<name>_RTL`), and switches between the sets by the chosen language; the error dialog and the finished, cancelled and failed pages follow. The helper's questions and the details box, and a chain's setup program, read right to left in such a language. A package without one is unchanged, byte for byte.
  - Checked on Windows 11 (26200, Korean): each of the sixteen languages installed through all its pages (language, welcome, license, folder, ready, progress with the details box, finished; exit 0); Arabic also through the maintenance page, Cancel's question, a refused older version (the mirrored error dialog and failed page) and a switch from Korean on the language page. The pictures were looked at.

### Changed

- **The details box takes each language's character set from its LANGID** (`RpDetLcid_<code>`), not from a table of four CJK languages, so Greek, Cyrillic, Thai, Hebrew, Arabic and the rest draw in their own sets on any Windows. Korean keeps its ₩.

### Fixed

- **A Vietnamese details box draws backslashes and one face.** Letters with two marks (ộ) are outside Vietnamese's code page, and RichEdit's automatic font choice moved them, with the path after them, to the system's CJK face (won signs on a Korean Windows, seen on Windows 11); the box now keeps the language's face, which has them all.

### Good to know

- The files-in-use dialog stays left to right (Windows Installer finds it by name), and the command line prints right-to-left text in its stored order (a console has no right-to-left layout).
- The new translations were made after Windows' own installer vocabulary, not by native translators; a correction needs only the `.po` file.
- Microsoft's ICE rules (darice.cub) pass for 59 test packages, one with Arabic and Hebrew among its languages; ICE45 warns that the mirrored controls set the right-to-left attribute bits (0x20, 0x40, 0x80), which Windows Installer documents and which the mirrored pages use (reviewed, as a warning).

## [0.44.0] - 2026-10-15

### Added

- **Twelve more languages come with rubrapack: Portuguese of Portugal (`pt_PT`), Dutch (`nl`), Swedish (`sv`), Danish (`da`), Norwegian Bokmål (`nb`), Finnish (`fi`), Polish (`pl`), Czech (`cs`), Ukrainian (`uk`), Hungarian (`hu`), Romanian (`ro`) and Turkish (`tr`)** - 22 built-in packs in all, each complete: every command-line text (`--lang fi`) and every installer text (the dialogs, the status line, the details box, the helper's messages, setup.exe). `pt_PT` is chosen in advance on a Portuguese Windows (2070); `pt_BR` now only on a Brazilian one (1046). All 22 packs pass GNU gettext's `msgfmt -c`.
  - Checked on Windows 11 (26200, Korean): one package with seven of them (x64), one with the other five (x86), each language installed through its pages (exit 0); the pictures were looked at.

### Changed

- The error for an unknown `--lang` / `RUBRAPACK_LANG` code and `help` list the built-in languages from the packs themselves (`built in: en, ko, ...`), so the list never goes stale. Those message texts changed in every pack.
- The limits on packs grew with them: 64 packs a run, 64 languages a chain may carry.

### Fixed

- **An x86 package on 64-bit Windows shows the details box in the page's face too.** The 32-bit helper could not hand its format to the 64-bit dialog; the format now goes to an address below 2 GiB in the dialog's process, which a 32-bit pointer reaches (seen on Windows 11: Segoe UI, as with x64).
- **The details box of a Chinese or Japanese page draws backslashes, not won signs.** The box takes the dialog language's own face (`RpDetFont_<code>`: Microsoft JhengHei UI for `zh_TW`, Microsoft YaHei UI for `zh`, Yu Gothic UI for `ja`) with that language's character set; with the default set RichEdit gave a Chinese line the system's CJK face (Malgun Gothic on a Korean Windows) and the path after it stayed in it (seen in the 0.43.0 pictures; checked again on Windows 11: backslashes).

### Verified

- A standard user's elevated installation shows the details box: 6/6 - the standard account installs a per-machine package through its pages, elevated by the AlwaysInstallElevated policy set for the test only (the consent prompt cannot be driven on Windows 11) and taken away afterwards; msiexec 0, the product in Program Files and HKLM, the box filled.


## [0.43.0] - 2026-10-13

### Added

- **Language packs: a language is one file.** English is in the program; Korean is now `resources/lang/ko.po` (built in); any other language is supported by adding `<code>.po` (gettext PO), with no change to rubrapack. A pack's header names the language (`X-Rubrapack-Name`, `-LangIDs`, `-Font`); an entry without `msgctxt` is a command-line text (`msgid`: the English text), one with `msgctxt "installer"` a text of the installers (`msgid`: the text's ID - dialogs, `Action.*` for the status line, `Details.*` for the details box, `Setup.*` for a chain's setup program). Packs are looked for built in, in `RUBRAPACK_LANG_DIR`, in `lang/` beside the source, in `lang/` beside rubrapack.
  - `--lang <code>` takes any language with a pack. `[ui] languages = ["ja"]` takes texts, name, LANGIDs and font from `ja.po` (the source's `[ui-text]`, `name-ja`, `langid-ja`, `font-ja` still win; what neither has is RP1202). `[chain] languages` gives setup.exe a pack's texts.
  - Nothing in the code names a second language any more: the dialogs' texts, the status line, the helper DLL's messages and labels (properties per language, `RP_LANGS` maps a user's LANGID to a code), setup.exe (a texts block in the manifest, picked by the user's display language - Korean for a Korean user, where it was English only), the manual links of `explain`.
  - `RUBRAPACK_LANG_MISSING=<file>` lists the texts a pack lacks during a run.
- **Nine more languages come with rubrapack: Japanese (`ja`), Chinese - Simplified (`zh`) and Traditional (`zh_TW`) -, Spanish (`es`), French (`fr`), German (`de`), Portuguese of Brazil (`pt_BR`), Russian (`ru`) and Italian (`it`)**, each a complete pack beside Korean (`resources/lang/<code>.po`, built in): every command-line text (`--lang ja`) and every installer text - the dialogs, the status line, the details box, the helper DLL's messages, setup.exe. `[ui] languages = ["ko", "ja", "zh_TW", "ru", "it", "pt_BR", "de"]` builds from the source alone (English and at most seven more in one package). `zh` is chosen in advance on Simplified Chinese Windows, `zh_TW` on Taiwan, Hong Kong and Macao; `pt_BR` also on a Portuguese Windows. All ten packs pass GNU gettext's `msgfmt -c` (1202 messages each).
  - A language code may now name a region's variant as gettext does: `zh_TW`, `pt_BR` (2 or 3 lower-case letters, `_`, two capitals), in `[ui] languages`, `text-zh_TW` and the other `-xx` keys, `--lang` and `[chain] languages`.
  - A pack file of a built-in language's code (`RUBRAPACK_LANG_DIR`, `lang/` beside the source or the program) now comes before the built-in one and replaces it; the built-in packs are the last place looked.
  - Every package's helper messages (the preflight's questions, the maintenance question of a package without dialogs) carry all built-in languages, picked by the user's language when no dialog chose one (`RP_LANGS`: the dialogs' own languages first).
  - The language page with four languages or more: the line under the heading is the language chosen in advance (all of them do not fit its two lines); the heading still names the page in every language.
  - Checked on Windows 11 (26200, Korean): two packages (ko ja zh es fr de; zh_TW ru it pt_BR), installed with each language (language page, welcome, license, progress with the details box and status line, finished; exit 0), the language page on Korean Windows, the German maintenance page. The pictures were looked at: no missing glyphs, no cut text.
- **Before a removal, what is in the product's folders but was not installed with it is asked about** (`[package] extra-files`, default `"ask"`). The preflight looks at the package's own folders before anything is removed; whatever is not the package's (not one of its files, shortcuts, INI files, `[remove]` names or folders) is listed - the first 15 and how many more - with three answers: **Yes** deletes them too (the folders go with everything in them, at the end of a removal that succeeded, the way `[remove] recursive` wipes: never through a link, never a Windows folder, not a folder another installed product uses), **No** removes the product and keeps them, **Cancel** stops with nothing removed. A silent removal (`/qn`) stops with 1603 before anything is removed and the log names each item, unless the command line says `RPEXTRA=delete` or `RPEXTRA=keep`. `extra-files = "keep"` is the old behavior (no question), `"delete"` deletes without asking. An upgrade removing the older version is not asked; folders the package wipes anyway are not looked at.
  - New installer texts `PreflightExtra`, `PreflightExtraSilent`, in all ten packs.
  - Checked on Windows 11 (26200): 8/8 (/qn with extra files: 1603, nothing removed, the log names them; RPEXTRA=keep and =delete; no extra file: no question; an upgrade: no question, extra files kept; /qb: the question in Korean listing the files, and Cancel, No and Yes).
- **The install folder page asks about a folder that holds something**, when the package wipes that folder at removal (`[remove] recursive`): a page says a removal deletes everything in it, with **Choose another** (the default) and **Use this folder**. A silent installation is not asked.
- **A per-user removal leaves no held file behind for good.** Without administrator rights Windows Installer cannot queue a file a program still holds; the removal now notes each of the product's files that is still there, and the cleanup task deletes it once it is free.
- **The Windows 11 menu's identity package has the package's icon**: its three logos are made from `[arp] icon` (its largest 32-bit image), not a plain square.
- Checked on Windows 11 (26200): 7/7 (the folder question: asks, Choose another returns, Use this folder goes on, a new folder is not asked), 8/8 (a standard user plants a junction and a hard link to an administrator's folder and file in a ProgramData folder the removal wipes: both are whole afterwards; a per-user removal by the standard user with a file held: noted, the task registered, the task's program deletes it once free), setup.exe's question and every other Korean text come from the pack.

### Fixed

- `lint` of a package printed its findings in English under `--lang ko` (they were formatted before the language was looked at).
- **The details box shows its lines in the dialogs' face** (Segoe UI, 8 points). They came in RichEdit's default font - larger than the page's and, on a Korean Windows, with the backslash drawn as ₩. The helper DLL sets the box's character format (written into the dialog's process for the message; RTF sent as text is shown literally, tried).
- A build check also looks that the texts sharing a page do not share an access key; it found two in the new packs, fixed before release: Italian Back and Install on the license page (both I; Install is now I&nstalla), Spanish No and Abort in the error box (both N; Abort is now &Anular). The Italian one was seen on Windows 11 first: Alt+I went back.
- With several dialog languages, their actions that choose a language in advance shared two sequence numbers (ICE82 warns); each has its own now, in the order of `[ui] languages`. The language actions also use the numbers 801-999 when 101-799 run out.
- Four `lint` messages of a package (a missing required property, a GUID not in registry format, ProductCode equal to UpgradeCode, files without a Media row) stayed English under `--lang`; the check of the packs did not see them.
- `resources/lang/ko.po` held two texts (`PreflightAsk`, `PreflightSilent`) with raw carriage returns; they are written `\r` now (same bytes in a package).

- **The progress page shows what is being done** (`[ui] details`, default `true`): a scrolling box under the bar fills while the installation, removal or repair runs. Each step Windows Installer starts is a line (its description, in the dialog's language), and under it each thing done: a file copied or removed with its folder, a registry value with root and key, a shortcut with where it goes, a folder, a service, an environment variable, an INI value, a font, the source's own `[action.*]` by its ID, and what a rollback takes back. The check box **Show the full log** (`DetailsFull`; `RPDETAILSFULL=1` on the command line) turns the box to the log file's own lines, during the run too.
  - How: the box is a `ScrollableText` control of `RpProgressDlg`; the helper DLL's `RpDetails` (asynchronous, in the UI sequence at 1290, before `ExecuteAction`) reads the log of the run as it grows (`MsiLogFileLocation`; `MsiLogging` is now `voicewarmup!`, each line written at once) and appends to the control with the edit control's own messages, from its own process. The readable lines are made from the script's operations in the log (`Executing op: FileCopy(...)`).
  - It ends when the log says `ExecuteAction` has ended, when `RpDetailsDone` (1301) sets its event, when the box is gone, or when nothing was logged for three seconds and no installation holds Windows Installer's execution mutex. It never fails or holds the installation: no log, no box or no line only means an empty box.
  - `[ui] details = false` leaves the box, the check box and the action out. `/qb` and `/qn` have none. With `save-log = false` the log is still kept while `details` is on.
  - Checked on Windows 11 (26200): 16 checks (Korean lines for an installation and a removal; the full log from the start and by ticking the box during a slowed installation; a failing installation ends 1603 without waiting on the box and shows its rollback, also when the log is one named with `/l` without the flush flag; `/qn` and `/qb` as before).

- **`--lang <code>`: the language of what the command line prints.** `rubrapack --lang ko ...` (anywhere on the line, also `--lang=ko`), or the environment variable `RUBRAPACK_LANG=ko`, gives Korean for everything a person reads: errors and warnings (`오류[RP1201]`), `help`, the result lines, `explain` (with its list of messages), the questions of `new -i` and `edit`, `verify`'s report. `en` is the default, so nothing changes for a script that says nothing; the option wins over the variable; another code is RP0003.
  - Stays as it is: diagnostic and exit codes, `inspect`'s dumps, `schema`, the structure of `--json` (its `message` texts follow the language), and everything written into a package or a source file. It never changes what is built.
  - How: the English texts stay where they are written; `src/core/lang_ko.c` holds one row per text, { English, Korean }, looked up by the English text (`rp_diag_error`, `rp_srcdiag_add`, `rp_lang_format`, `TR`). A Korean row is not a printf format: it names the English conversions by number ({1}, {2}; {-3} for one that has no place in Korean, a plural "s"), so it may reorder them and can never read a value that is not there. A phrase handed in as a `%s` value (a reason) is looked up too.
  - `help` names the option: its usage line is now `usage: rubrapack [--lang en|ko] <command> [arguments]`.
  - 1015 rows. A check fails when a text of `src/` has no row, a row is stale, or a row names a conversion its English does not have.

## [0.42.0] - 2026-10-13

### Added

- **Remove asks once more.** The maintenance page's Remove no longer removes at one click: it leads to a page (`RpRemoveDlg`) that says what goes - the program's settings and data too, when the package wipes them (`recursive = true`, `on = "uninstall"`) - with Back as the default button, and only that page's Remove removes. The window of a package without dialogs (`ui = "none"`) and `setup.exe` (a chain) ask Yes / No, with No as the default; No leads back to the question. Uninstall in Installed apps and `msiexec /x` are as before (Windows asks there). Texts: `RemoveConfirmTitle`, `RemoveConfirmText`, `RemoveConfirmTextAll`, `RemoveAsk`, `RemoveAskAll`.
- **Change in every dialog set.** A package with a feature the user may turn on or off (not `hidden`, not `required`) has Change on its maintenance page in `basic`, `minimal` and `installdir` too, not only in `features`: it leads to the feature tree, and Install there adds the features turned on and takes out those turned off. The window of `ui = "none"` has no Change (`ADDLOCAL=`, `REMOVE=` on the command line).
- **The progress page's status line is the package's** (`ActionText` table): English and Korean, following the chosen language. It was Windows Installer's own, which follows Windows - "Updating component registration" under a Korean dialog on an English Windows. A package whose `languages` hold another language keeps Windows Installer's words, as a package without dialogs does.
- Checked on Windows 11 (26200): 12 checks (`ui = "minimal"`, English and Korean, RPLANGUAGE=ko: the status line during installation and removal is Korean with no English; `/qb` without RPLANGUAGE settles the user's language and the text with it; Change, Repair, Remove on the page; Change, the tree, the optional feature turned on with the keyboard, Install adds its file; Remove shows the page with the wiping text, Back returns and nothing is removed, Remove there removes and wipes), 16 checks (none: Remove, No leads back and removes nothing, Yes removes; basic: Back and Cancel remove nothing; chain: Yes removes both).

### Changed

- The helper DLL and `setup.exe` are rebuilt (the second question).
- A package with dialogs in several languages sets the status line's texts in `InstallExecuteSequence` too (type 51 actions `RpL_<code>_<n>`, on `RPLANGUAGE`): the status line is formatted where the installation is done, not where the dialogs are. The language itself is settled there as well (`RpLangU_*`, `RpLangS_*`, `RpLangEn`), so a run without dialogs (`/qb`) shows the user's language.
- `[remove] recursive = true` on a folder of the user's profile (AppData, LocalAppData, the Start menu, the desktop) makes no folder at installation any more: its component sits at `TARGETDIR` and has no `CreateFolder` row (0.41.0 created it, empty). Elsewhere (the install folder, ProgramData) the folder is made by the installer as before - a folder the program made itself would be the user's, with other rights. Every wiped folder is listed in `RemoveFile` without a name, so that the installer removes it when it is left empty.

### Fixed

Found by Microsoft's ICE rules (54 packages; it had not been run since 0.8.0):

- `[remove] recursive = true` on a folder of the user's profile gave a package with two ICE errors (ICE38: a component in the profile without an `HKCU` key path; ICE64: a profile folder not in `RemoveFile`). See Changed.
- A `[remove]` name that is not an 8.3 name (`*.cache`, a name with a space) was written as it stood, which `RemoveFile.FileName` does not allow (ICE03). It is now `short|long` (`*.CAC|*.cache`). Removal worked before as well.
- The four `RP_MenuData` actions of a `[menu]` package shared one sequence number (ICE82, a warning). They have 1014 to 1017.
- The list of reviewed ICE warnings now has ICE33 (classes, ProgIds and verbs as registry values: by design), ICE57 (an `HKMU` value beside a per-machine key path) and ICE69 (a `[#File]` of another component of the same feature); any ICE error fails it.

### Unchanged, by decision (2026-10-13)

- A silent removal (`/qn`) with one of the product's programs open still stops with 1603, unless the package says `close-programs = "always"` or the command line `RPCLOSE=yes` (then the programs are asked to close and, a few seconds later, ended) or `RPCLOSE=no`. The manual says so for a removal now.

## [0.41.0] - 2026-10-11

### Added

- **A removal can wipe what the program made itself.** `[remove.ID] recursive = true` (with `on = "uninstall"`, no `name`) deletes the folder with every file and folder in it; `[registry.ID] remove = true, on = "uninstall"` (no `name`) deletes the key with its values and every key below it. Until now a removal took only what the package installed, so a settings file left the install folder behind, and AppData folders and `HKCU` keys stayed.
  - Only a real removal (Installed apps, the maintenance page's Remove, `msiexec /x`, a feature taken out): **an upgrade never wipes**. The deleting is done by commit actions of the helper DLL, after the removal has succeeded, so a removal that fails and rolls back has touched nothing.
  - The user's profile and `HKCU` are deleted with the user's own rights (`RP_PurgeUser`), the rest of a per-machine package by SYSTEM (`RP_PurgeMachine`). They are those of the user who removes the product; other users' stay. A per-machine package may name `HKCU` for this.
  - No link is followed: each file and folder is opened as itself, checked by its handle to be where its name says, and deleted by that handle; a junction goes as a link and what it pointed at is left alone. Registry keys likewise. A file a program holds stays, with its folder.
  - Kept, with a log line (`rubrapack: purge:`): a drive's root, a folder that is or holds one of Windows' own folders, anything inside the Windows folder, a folder in which another installed product has a component.
  - Refused at build (`RP1316`): a folder below `SystemRoot` or `Temp`; a key not below `Software` or a whole branch of `Software\Microsoft`, `Classes`, `Policies`, `Wow6432Node`; `HKCR`; `recursive` with `name`, `upgrade` or another `on`; a merge module. An MSIX needs none of it (and refuses the registry form as it does `remove`).
- Checked on Windows 11 (26200, 12 checks): an install folder, a ProgramData folder, an AppData folder (files, sub folders, a read-only file, a junction to a folder outside), an HKLM and an HKCU key with subkeys - an upgrade keeps all of it; a removal made to fail keeps all of it; `msiexec /x {ProductCode} /qb` (what Installed apps runs) leaves none of it and the junction's target whole; a held file stays with its folder; a folder with another product inside is kept; the same per user as the standard account.

### Changed

- The helper DLL imports `ntdll.dll` (NtDeleteKey: a key is deleted by its handle).

### Fixed

- A radio or combo control of an author's page whose `values` has a name that cannot stand there (`"$(ProgramFiles)"`) made `build` read a null pointer after reporting RP1404, when another value followed. Found by fuzz2 (M173).

## [0.40.0] - 2026-10-11

### Added

- **Every package asks what to do when its product is already installed** - the same `.msi` opened again (a double click, `msiexec /i`, Modify in Installed apps) offers Repair and Remove. `minimal`, `installdir` and `features` had the maintenance page; now `basic` has it too, and a package without dialogs (`ui = "none"`, the default) gets a small window from the helper DLL (`RP_Maintain` in the UI sequence: Repair, Remove, Cancel; English, Korean for a Korean user; texts `MaintTitle`, `MaintText`, `Repair`, `Remove`, `Cancel`). Nothing is asked when the command line has chosen (`REINSTALL`, `REMOVE`, `ADDLOCAL`, `/f`, `/x`) or below the full UI level (`/qn`, `/qb`, `/qr`), so silent runs are as before.
- **`setup.exe` (a chain) started again with every package installed asks too**: Repair repairs the installed packages, Remove removes them, Cancel ends with 1602. `/repair` is the switch for the first (beside `/uninstall`); `/quiet` and `/passive` ask nothing. A repair runs each installed package from the setup program's own copy (the folder it was installed from is gone by then, and a missing file needs the package).
- Checked on Windows 11 (26200, 14 checks): the Installed apps entry after `/qn`; `ui = "none"` opened again - the window in Korean, Cancel 1602 with nothing changed, Repair putting a deleted file back, Remove removing the product, `/qn` asking nothing; `ui = "basic"` - the page's Repair and Remove; what Installed apps' Uninstall runs (`msiexec /x {ProductCode} /qb`); a chain started again - Cancel, Repair of both packages, Remove of both. Settings > Installed apps lists a `[menu]` product once (its identity package is not a second entry).

### Changed

- `[arp] no-remove` no longer needs `ui = "minimal"` or above (RP1316 is now only "not with `no-modify`"): every package has a Remove behind Modify.
- A package without dialogs now always carries the helper DLL, one custom action and ten text properties more.

### Fixed

- A `license-xx` in `[ui]` whose value has a name that cannot stand there (`$(ProgramFiles)` inside the path) made `build` read a null pointer after reporting RP1404. Found by fuzz2.


## [0.39.0] - 2026-10-10

### Added

- **`[menu.ID]`: an item of Explorer's right-click menu that starts a program of the package** - in the classic menu (Windows 10; "Show more options" on Windows 11) and in the Windows 11 menu, from one table and without code from the author. `on` says where it shows: file types (`".png"`), `"*"` (every file), `"folder"`, `"background"` (the empty part of a folder), `"drive"`, or `"assoc:ID"` (the file type of an `[assoc.*]`); `text` and `text-xx` its text; `target` the program (`file:ID`) and `args` its arguments (`"%1"` is the selected path); `icon`; `parent` puts it into a sub-menu (a `[menu.*]` without target); `multi` says what several selected items mean (`"each"`, `"one"`, `"single"`); `extended` shows it only with Shift (classic menu); `windows11 = false` keeps it out of the Windows 11 menu.
  - The classic menu gets registry verbs (no code runs in Explorer). With `text-xx` the text is the installation's language.
  - The Windows 11 menu shows only what a package with identity declares. An MSI therefore installs two more files beside the item's program - `rubrapack_menu.dll`, rubrapack's menu part (a COM server that runs in dllhost.exe, never inside Explorer, and reads what to show and start from the registry), and `rubrapack_menu.msix`, a small identity package (a manifest and logos) - and the helper DLL registers that package for the program's folder at installation and removes it at removal. **No certificate is needed**: the package is unsigned in the form Windows accepts from an elevated installation; with `--key` and `[msix] publisher` it is signed. Where the package cannot be registered (an older Windows, a per-user installation by a user without administrator rights) the items are in the classic menu only, and the installation goes on.
  - Where the package is registered Windows shows its items in the classic menu as well, so the registry verbs are switched off there (`LegacyDisable`) - each item shows once.
  - In an MSIX the same table puts the menu part into the package, declares the items in the manifest and writes what the part reads into the package's registry.
  - The preflight does not count the menu part's own host: after someone used an item, a `dllhost.exe` keeps `rubrapack_menu.dll` loaded for a while; it is ended without a question (it holds nothing of the user's), so a silent repair or upgrade is not stopped by it.
  - Checked on Windows 11 (26200, 17 checks): `/qn` installation registering the package for all users, the item in the Windows 11 menu in Korean, the program started with the selected folder in that folder, two items of one file type grouped by Windows under the product's name, each item once in the classic menu, an upgrade carrying the package to the new version, removal leaving neither package nor registry values nor files; a silent repair right after the item was used; a per-user installation from an elevated session (registered for that user) and by a standard user (the unsigned package is refused there, 0x80073D19: the classic verb works on its own). An unsigned test MSIX with the same items: shown and started.
- `[assoc.ID]`: `content-type` (the extension's media type; an MSIX's `ContentType`), `perceived-type` (`image`, `text`, `audio`, `video`, `compressed`, `document`, `system`, `application`) and `default = false` (the program is only offered under "Open with"; the extension's own value is left alone).
- The menu part has an opt-in log: with the value `MenuLog` (a file's path) under `HKCU\Software\rubrapack`, each chosen item and the command it starts are appended there.

### Changed

- Every `[assoc.ID]` now also lists its prog-id under the extension's `OpenWithProgids`, so the program shows under "Open with" where another program has the type. Packages with file types get one more registry value per extension.


## [0.38.0] - 2026-10-07

### Security

A review of the whole source (2026-10-06/07). The first five are in the helper DLL, the cleanup program and the setup program that packages carry: a package built with an earlier version keeps the old parts until it is built again.

- **Cleanup task, per machine: the folder of the program that runs as SYSTEM came from the user's environment.** The action that prepares the task runs as the user who started the installation, read `%ProgramData%` there and handed the path to the action that runs as SYSTEM, which wrote `rubrapack_clean.exe` into it and registered the task. A user who can start a repair of an installed product could point that at a folder of their own. The SYSTEM action now asks Windows for the folder itself and takes no path from the other action.
- **Cleanup task, per machine: a folder level a user made first was accepted.** `%ProgramData%` lets users create folders; only the deepest existing level's owner was checked, and none when the last level did not exist yet. Each level (`rubrapack`, `cleanup`, `{ProductCode}`) is now made with the protected access list or must already be a real folder owned by SYSTEM, Administrators or TrustedInstaller (its access list is then reset); otherwise no task is registered. The program and its list are written as new files.
- **`[remove] upgrade = false`, per machine: the backup folder under `<volume>\Config.Msi` was not checked.** Where `Config.Msi` did not exist it was created with the volume root's inherited access list, and one a user had made was used as it was - the files moved back by a rollback, and the deletions at commit, then happened in a place the user controlled. `Config.Msi` and the backup folder must now be made by the action or owned by a trusted account, on every move, move back and deletion; if not, the file is left for the restart instead.
- **Cleanup task, per user: it ran with the highest available rights from a folder the user's own programs can write.** For an administrator that is a program replaced by anything running as that user and then run elevated. The per-user task now runs without elevation; the task's own access list names the user, so it can still delete itself when an elevated installation registered it (checked on Windows 11 with an elevated per-user installation and with a standard user account: the task is registered and deletes itself).
- **setup.exe (chain): the packages were unpacked into `%TEMP%` and installed from there.** Running elevated, a program of the same user without elevation could replace a package between its check and its installation. The elevated setup program now makes its folder for SYSTEM and Administrators only. A package ID in a damaged setup program that is not a plain short name is refused (it names the temporary file; it could overflow the path buffer).
- **`new --from`: an icon's key in the package was used as a file name.** A package whose icon key was `../x.ico` got that file written outside `dist/_icons`. The name is now one plain component.

### Changed

- **`guard = true`, per machine: a folder that does not exist yet now passes only when the deepest folder above it that does exist is owned by SYSTEM, Administrators or TrustedInstaller.** Before, any folder that was not there passed, also inside a folder a user owns - where the new folder takes that folder's permissions and its owner can put another folder in its place. Installing under `Program Files` is unaffected; a first installation into a new folder under a folder someone else owns now stops with the guard's message (1603). Per-user packages are checked as before.
- **The per-user cleanup task no longer runs elevated** (see Security).

### Fixed

- Helper DLL: a per-user `[remove] upgrade = false` made its backup folder with an access list naming only SYSTEM and Administrators, which shut a standard user out of the folder just made (the files then waited for the cleanup task); it now takes the temporary folder's own access list.
- Helper DLL and cleanup program: a path longer than the buffer is no longer cut short (a cut path is another path): the operation is skipped. Product and upgrade codes are checked to be GUIDs before they go into a path, a task name or a command line.
- MSIX launcher for console programs: the program started now inherits the standard handles, so a redirection or a pipe (`app > out.txt`) reaches it.
- `build` of a merge module without any component no longer reads through a null pointer; a `[files]` pattern no longer does so when memory runs out.


## [0.37.0] - 2026-10-06

### Added

- The preflight: before an installation, an upgrade or a removal changes anything, the package looks which programs use the product's files - its own programs that are running and other programs that have one of its DLLs loaded - shows how many and their names, and asks whether to close them all (Yes: a close request to their windows, then ended after a few seconds; No: go on without closing, they keep the old files until reopened; Cancel: stop). For an installation or an upgrade it also checks that each existing package folder is one the installer may delete in and that the older version still has its cached package; if not, it says what is wrong and to remove the product first, and installs nothing. On by default; `[package] preflight = false` leaves it out, `close-programs = "ask" | "always" | "never"` sets the answer. New texts PreflightAsk, PreflightSilent, PreflightFolder, PreflightCache. Checked on Windows 11.

### Changed

- **A silent run (`/qn`) now stops with an error (1603) when programs use the product's files**, naming them in the log, instead of going on. `RPCLOSE=yes` closes them all and goes on; `RPCLOSE=no` goes on without closing (what `/qn` did before). Scripts that upgrade or remove a product whose files are in use - an input method always is - must add one of the two.

## [0.36.0] - 2026-10-04

### Added

- `[feature.ID] default-when = "<condition>"` (with `level` above 1): a feature that is off by default is on by default at the first installation when the condition holds - for a part that was installed before as a package of its own (found by a search) and that this package now replaces (`replaces`), so a silent upgrade keeps it. Checked on Windows 11: a silent upgrade of a real product with both separate Chinese packs ends with one product and both features installed.

## [0.35.0] - 2026-10-04

### Added

- `[package] parent = "{UpgradeCode}"` and `remove-addons = true`: add-ons removed with their main product (such as its language packs). An add-on names its main product's upgrade code; installing it writes its product code under `SOFTWARE\rubrapack\Addons\<that code>` (HKLM per machine, HKCU per user), removing it takes the value away. When the main product with `remove-addons` is really removed (not replaced by an upgrade), its cleanup task starts at once, waits for the removal to end and removes every add-on still named there with `msiexec /x /qn`, whichever way the main product was removed; one that cannot be removed then is tried again at the task's next run. Two packages cannot be removed in one Windows Installer run, so the add-ons go seconds after the main product. Needs the cleanup task; MSI only. Checked on Windows 11: an upgrade keeps the add-ons, a removal removes both within 40 seconds.
- `[package] replaces = ["{UpgradeCode}", ...]`: products this package takes the place of - say, add-ons that become features of it. Installing it removes every installed version of them in the same run, as an older version of itself, so no two products own the same files. MSI only. Checked on Windows 11: a main product whose new version replaces two add-ons ends with only the new version installed.

### Changed

- During a removal (the maintenance page's Remove, or `REMOVE=ALL`), the progress page and the last pages say so: "Removing ...", "Removal complete - ... has been removed", "Removal cancelled", "Removal failed - ... rolled back; the product is still installed" (Korean too), instead of the install texts. New texts RemovalProgressTitle, RemovalExitTitle, RemovalExitText, RemovalUserExitTitle, RemovalUserExitText, RemovalFatalTitle, RemovalFatalText; another language that does not give them uses its own install texts. Checked on Windows 11: Remove on the maintenance page ends on "Removal complete". The maintenance page's Remove event leaves REMOVE unset, so the button also sets RP_REMOVING.

## [0.34.0] - 2026-10-03

### Added

- `[arp] no-remove = true`: Installed apps shows no Uninstall for the product; it is removed through Modify, which runs the package's own dialogs. Settings' Uninstall runs `msiexec /qb /x`, Windows Installer's own reduced window, whose files-in-use box is in English with Cancel as the default - for an input method or a shell extension, which nearly every program holds, that box always comes; through Modify the package's own dialog (Continue the default) comes instead. Needs `[package] ui` = minimal, installdir or features and no `no-modify`. Checked on Windows 11: Settings runs `msiexec /qb /x {ProductCode}` and ignores UninstallString; with the key Uninstall is greyed out and Modify opens the package's maintenance page.

### Fixed

- The cleanup task could miss what its own removal left (seen with 0.33.0: a held DLL's copy in Config.Msi stayed until the restart). It told its own deletions from earlier ones by their position in Windows' list, and positions move when another cleanup task or a rescue takes an entry out. It now records the earlier deletions by path before the installation's script runs. With `RUBRAPACK_CLEAN_LOG` set, the cleanup program writes what it does to that file (for diagnosis by hand; the task never sets it).

## [0.33.0] - 2026-10-03

### Added

- Rescue: a per-machine package takes back the restart deletions an earlier removal queued for paths it installs. Windows Installer keeps an identical file already at such a path ("Won't Overwrite") and leaves the old deletion, so the restart would delete the new owner's file; the package now cancels it as it installs (queued again if the installation fails). The cleanup task likewise deletes nothing whose deletion was taken back or that an installed product now has at that path (found in the products' cached packages), and per machine takes that deletion back itself - which also covers packages made by other tools. Checked on Windows 11: after a removal with held files, a rubrapack package installing the same files leaves nothing queued; a package without the helper leaves the deletions, and the first product's cleanup task keeps the files and takes the deletions back.
- The cleanup task: a package that removes or replaces files (a removal, an upgrade, a repair) registers a scheduled task, `rubrapack cleanup {ProductCode}` (per user, followed by the user's SID). Two minutes later, then at logon and every 15 minutes, it deletes what the installation left for the next restart - files in the package's folders and the installer's backup copies of them in Config.Msi - as soon as nothing holds them, then the package folders left only because of them, and itself; with nothing to do it goes at its first run, and after 30 days it leaves the rest to the restart. SYSTEM for per-machine packages, the user for per-user ones, from a folder only that account can write; it deletes nothing else. Its program (`rubrapack_clean.exe`) is inside the helper DLL, which every package now carries. `[package] cleanup = false` leaves it out. Checked on Windows 11 per machine and per user: a first installation registers nothing; a removal with nothing held - the task goes at its first run; a data file held at removal - the task deletes it and the folders once the holder exits; an upgrade with the DLL loaded - the task deletes the old copy in Config.Msi.
- `[remove.ID] upgrade = false` (with `on = "uninstall"` or `"both"`): the removal does not run when an upgrade removes this version - only when the product or its feature is really removed. For files the new version still wants or that programs still running the old version may read again (such as built keyboard layouts). rubrapack's helper DLL does it instead of the RemoveFile table: the files are moved to a backup folder (the volume's Config.Msi; the temporary folder for per-user packages), put back if the removal fails, deleted when it succeeds; a held file is deleted at the next restart. It works from the first version built with it. Checked on Windows 11: upgrade keeps the files (a plain [remove] in the same package still removes its own), a failing removal puts them back, the removal deletes them and leaves no backup, a held file is queued for the next restart.

### Changed

- The files-in-use dialog (shown when a program with a window holds a file being replaced or removed - for an input method or a shell extension, nearly every program) now says what really happens and defaults to going on: its Ignore button is the default and reads Continue, and the text says the files are replaced now, programs already open keep the old files until they are reopened, and no restart is needed (with `reboot = "allow"`: Windows may ask to restart at the end). The old text told the user to ignore and have the files replaced at the next restart, which rubrapack packages never needed. New built-in texts `Continue` and `FilesInUseTextRestart` (a language other than English and Korean gives them with `[ui-text.*]`).

## [0.32.0] - 2026-10-02

### Changed

- Preview handlers in an MSIX: a `[handler.*]` with `kind = "preview"` goes into the package's file type association (desktop2:DesktopPreviewHandler, before the thumbnail handler) instead of being refused. Checked on Windows 11: Explorer's preview pane shows the packaged preview handler's window, as it does the MSI's.
- A warning (RP1612) when an MSIX preview handler's `[com.*]` class is not `threading = "sta"`: the package's surrogate then calls it on a thread without a message loop, and its window stayed blank in our tests (Windows' prevhost, which the MSI uses, always calls on its own STA).
- A property handler is still refused in an MSIX (RP1612), now with the measured reason: Explorer's Details tab showed the MSI-installed handler's values and nothing from the same handler in a package.

## [0.31.0] - 2026-10-02

### Added

- `rubrapack explain [RPnnnn]`: what a diagnostic code is about, the messages that carry it (all of them, gathered from the code), what to do, and the manual's address; without a code, the ranges.
- `--json` for `lint` (sources, packages, `--previous`, MSIX) and `inspect <file.msi>` (every table, one table, `--summary`): one JSON object on stdout with the usual exit code. lint's object has the file, exit code, error and warning counts, and each diagnostic's file, line, column, severity, code and message.
- `rubrapack schema`: the JSON Schema of sources (36 tables, their keys, required keys, booleans and numbers), made from the parser's own key lists, for editors - with Taplo-based editors (VS Code's Even Better TOML) `#:schema ./rubrapack.schema.json` as a source's first line completes keys and marks misspelled ones.
- `rubrapack help` lists `explain` and `schema`; `new --from` is in `new`'s usage.
- The Windows check covers paths over 260 characters (extract, build, lint).

## [0.30.0] - 2026-10-02

### Added

- Explorer handlers: `[handler.ID]` with `kind` (`thumbnail`, `preview`, `property`), `class` (a `[com.*]` class of a DLL of the package), `types` and, for a preview handler, `description`. In an MSI: the types' ShellEx values (thumbnail, preview), the PreviewHandlers list and Windows' preview host as the preview class's AppID, PropertySystem\PropertyHandlers (property; per-machine packages). In an MSIX: a thumbnail handler in a file type association of the package (desktop2:ThumbnailHandler). Checked on Windows 11 with a real handler DLL: from the MSI the shell's thumbnail, the property handler's System.Title and the preview handler made in prevhost; from the MSIX Explorer's thumbnails; after removal none of them.
- A packaged preview or property handler is refused in an MSIX (RP1612; `msi-only = true` keeps it for the MSI): its class reaches the package's COM catalog, but Windows 11 did not use it in our tests.

## [0.29.0] - 2026-10-02

### Added

- `rubrapack new <file>.toml --from <package.msi> [--dist <new folder>] [--publisher "CN=..."]`: a source made from an existing MSI, for moving a package made by another tool to rubrapack. The files are extracted beside the source as `extract` lays them out; the source carries the name, version, architecture, upgrade code, folders, files (with the component code of each key-path file, so a new version upgrades the original), features (levels, hidden, required, follow-parent, level-0 conditions), registry values (string, expandable, integer, binary, multi-string; 32-bit view), shortcuts (with their icons), environment variables, INI values, services, public properties, launch conditions, copies, removals, empty folders, fonts, permissions and the Installed apps settings; for a package rubrapack made, also its dialog set, install folder page, launch box, save-log, actions, qword values, guard and downgrade message. Folder and file keys that are not rubrapack IDs are renamed and every [#key]/[key] reference follows. What a source cannot say (custom actions, the original's own dialogs, searches, other tables) is listed at the end with row counts, with every change made (the product code, which a new version must not share; a folder at the root of a drive; a per-user value in a per-machine package). `--publisher` also writes `[msix]` and `[msix-app]`, so the same source builds an MSIX. Checked: the test packages come back byte for byte (17 of them) or build; a package made by wixl converts, builds as MSI and MSIX, and installs on Windows 11; a new version built from a converted source upgrades the original in place.

## [0.28.0] - 2026-10-02

### Added

- COM classes from the source: `[com.ID]` with `file` (an .exe or a .dll of the package), `class`, `description`, `threading` (a DLL: sta, mta, both, neutral), `args` (a program), `prog-id`, `app-id`, `surrogate` (a DLL run in dllhost), `typelib`, `typelib-version`, `typelib-file`. In an MSI: HKCR values in the server's component (CLSID with InprocServer32 and ThreadingModel or LocalServer32, ProgID, AppID with DllSurrogate, TypeLib with win32/win64, FLAGS, HELPDIR), per machine or per user. In an MSIX: com:ComServer (ExeServer or SurrogateServer) and com:ProgId; app-id and typelib stay with the MSI (warning RP1612). Checked on Windows 11 with a real COM DLL: created by class ID, by prog-id and out of process through the surrogate; removal unregisters it.

## [0.27.0] - 2026-10-01

### Changed

- proven_c_lib v0.6.0 vendored (was v0.1.1), and used wherever it has the function: CRC-32, base64 and hex, UTF-8/UTF-16 conversion, sorting and binary search, the current time, integers read from text (where rubrapack checks a number - `--jobs`, `--limit-*`, version parts, hex qword values - one too large is now refused instead of clamped; the places that used atoi still read a bad number as 0), and the file side of the platform layer - reading, writing (written to a temporary, flushed to the disk, renamed, and on Linux the folder synced), creating, removing and listing files and folders, mapping a file - now one source for Linux and Windows, where long paths (over 260 characters) work as well.

### Added

- Save log button on the last pages (finished, cancelled, failed): it opens the standard Save As window and saves a copy of the log of this run (rubrapack's helper DLL, `RpSaveLog`). Packages with dialogs set `MsiLogging`, so Windows Installer keeps a log in the user's temporary folder even without `msiexec /l`; the button hides when there is no log. `[ui] save-log = false` leaves out the button, the logging and the helper. New built-in texts SaveLog and SaveLogFail (a language other than English and Korean gives them with `[ui-text.*]`).

## [0.26.0] - 2026-10-01

### Added (MSIX)

- Optional packages: `[msix] main-package = "Name"` (and `main-publisher` when the main package's publisher differs) makes a package that runs in the main package's container and installs only with it (uap3/uap4 MainPackageDependency). Without applications the package's own folder is INSTALLDIR.
- Modification packages: `modification = true` with `main-package` - files in the virtual file system and registry values for the main application, no applications of their own (rescap6:ModificationPackage, Windows 10 1903). Capabilities and virtualization settings on either kind are refused (RP1617): the main package's apply.
- Language resource packages in bundles: the texts of each language other than the package's own go into a resource package of that language (`<identity>_<version>_language-xx.msix`, ResourcePackage, no execution) with its part of resources.pri; the architecture packages keep the package's language. Windows installs only those of the user's languages (checked on a Korean Windows 11). `[msix] language-packs = false` keeps every language in each package.
- Bundles with resource packages (as Windows' makeappx writes them) read, inspect, lint and extract.

## [0.25.0] - 2026-10-01

### Added (MSIX)

- `[ini.*]` in an MSIX: the INI files are written when the package is built (ASCII, or UTF-16 with a BOM for other text) and go beside the program or into the virtual file system.
- `[env.*]` in an MSIX: an MSIX cannot change the computer's environment, so the variables go to the application's own processes. The application starts through rubrapack's launcher (`rubrapack\<AppId>.exe`, a console or a windows program to match the application; new parts rubrapack_launch(c)-*.exe built like the setup program), which sets them - a folder of the package as its real path, Windows folders and names read when the program starts - starts the program in its own folder with the same command line, and returns its exit code. Execution aliases and startup tasks go through it too.
- `[merge.*]` in an MSIX: the module's files (below `dir`, or in the VFS for standard folders) and registry values (in the package's hives); a module that needs custom actions, conditions, environment or INI entries, services, fonts or COM registration is refused.
- `[copy.*]`, `[ini.*]`, `[env.*]` and `[merge.*]` take `msi-only = true`.

Checked on Windows 11: the variables, both INI files (one through the VFS) and the exit code reach a console program started through its execution alias; a merged module's files are in the installed package and its values in Registry.dat.

## [0.24.0] - 2026-10-01

### Added (MSIX)

- `[msix] capabilities = [...]`: 55 capability names beyond runFullTrust, each written with the element Windows' manifest schema wants (Capability, uap/uap3/uap6/uap7:Capability, rescap:Capability, DeviceCapability, in the schema's order); an unknown name is refused (RP1616). All of them pass makeappx's schema check.
- `file-system-virtualization = false`, `registry-virtualization = false` in `[msix]`: write virtualization turned off (desktop6), with the unvirtualizedResources capability it needs; Windows build 18362 or later.
- `[msix-dependency.ID]` (name, publisher, min-version): framework packages such as Microsoft.VCLibs.140.00.UWPDesktop.
- `[msix-app.ID]` `background-color` and `hidden = true` (no Start menu entry).
- `[copy.*]` works in an MSIX: the file goes into the package once more at the copy's place.

Checked on Windows 11: makeappx accepts the manifests; the package and a two-architecture bundle install, depend on the installed VCLibs (the bundle's x64 package with x64 VCLibs), declare every capability, keep the hidden application out of the Start menu, carry both copies, and are removed.

### Changed

- README: the top line links the web manual (HTML ko, en).

## [0.23.0] - 2026-10-01

### Added

- Configurable merge modules: `[merge.ID] config = ["Name=value", ...]` answers a module's ModuleConfiguration items (text, integer, bitfield, key); items not given take the module's defaults. The values go where ModuleSubstitution says, as Microsoft's merge tool puts them: bitfields only change their mask's bits, `[=Item;n]` takes one part of a key, the null GUID becomes the feature's name, a default row that every answered KeyNoOrphan item replaced is left out. Unknown items, non-numbers for number items and empty values where one is needed are refused.
- `[merge]` leaves out the tables a module lists in ModuleIgnoreTable (and the configuration tables).

Checked on Windows 11: a configurable module made by Windows' msi.dll, merged by Microsoft's mergemod.dll with every item declined and with answers, gives the same tables as rubrapack's `[merge]`; the configured package installs with the answers in place.

## [0.22.0] - 2026-10-01

### Added

- Writing merge modules: a source with `[module]` (name, manufacturer, version, arch, `id` = the module's GUID, language, compress) in place of `[package]` builds an `.msm`: `rubrapack build runtime.toml -o runtime.msm`. Its folders start at `$(TARGETDIR)`; it holds dirs, files, folders, registry values, environment variables, INI entries, removals and copies. Every key it defines carries `.<GUID>`, also inside formatted values; it has ModuleSignature, ModuleComponents, ModuleInstallExecuteSequence, the empty tables ICEM04 asks for, and MergeModule.CABinet. Checked on Windows 11: Microsoft's module ICEs (mergemod.cub) report nothing, Microsoft's merge tool (mergemod.dll) merges it without an error into the same tables as rubrapack's `[merge]`, and the merged package installs and is removed.

### Changed

- `[merge]` keeps the merged module's ModuleSignature and ModuleComponents rows in the package, as Microsoft's merge tool does.

## [0.21.0] - 2026-10-01

### Added

- `sign` signs patches (`.msp`), and `verify` checks them - signed by rubrapack or by Windows' signtool. The MSI signature now covers storages (a patch's transforms) the way Windows' signer does; worked out against patches signed by signtool (one written by rubrapack, one by Microsoft's MsiMsp.exe). Checked on Windows 11: Windows calls a rubrapack-signed patch Valid, and it applies.
- Manual: Part IV, "Authenticode" - how storages enter `MsiDigitalSignatureEx` and the digest.

## [0.20.0] - 2026-10-01

### Changed

- A language's license text (`license-xx` as .txt or .md) is shown in that language's dialog face - its `font-xx`, or the language's usual face (Yu Gothic UI for Japanese, ...) - instead of Malgun Gothic or Segoe UI by its letters. The RTF carries the face's English name: rubrapack knows it for the faces of Korean, Japanese and Chinese Windows and the Nanum faces; for another local name the license keeps the language's face and the build warns (RP1319), since Windows' rich edit control ignores a face name it cannot read as ASCII (checked on Windows 11).

### Added

- `font-xx` is checked: a face name of 1 to 31 characters (RP1308).
- Manual: tutorial chapter 7, "Typefaces"; the reference lists each language's built-in face.

## [0.19.0] - 2026-10-01

### Changed (incompatible with earlier sources)

- Sources start with `format = 1`, the source format as one whole number. A source without it is taken for one of 0.18 or earlier and draws a warning (RP1108); a newer number needs a newer rubrapack.
- Paths start with `$(...)`: `path = "$(ProgramFiles)/Hello"`, `"$(INSTALLDIR)/docs"`, `"$(Fonts)"`. The old `ProgramFiles/Hello` is refused (RP1308).
- Folder names follow Windows' environment variables: `$(ProgramData)` (was `CommonAppData`), `$(SystemRoot)` (`Windows`), `$(ProgramFiles(x86))` (`ProgramFiles32`), `$(CommonProgramFiles)` (`CommonFiles`), `$(APPDATA)`, `$(LOCALAPPDATA)`, `$(TEMP)`; letter case does not matter.

### Added

- Windows names in values Windows Installer fills in (registry, environment and INI values, arguments, `do`/`undo`/`check`, `message`, `launch-args`): `$(USERNAME)`, `$(COMPUTERNAME)`, `$(USERPROFILE)`, `$(LOCALAPPDATA)`, ... become `[LogonUser]`, `[ComputerName]`, `[%USERPROFILE]`, `[LocalAppDataFolder]` at install time, or `%NAME%` in a `type = "expand"` registry value; `$(INSTALLDIR)` (any dir ID) becomes `[INSTALLDIR]`. Elsewhere they are refused (RP1404), as are build variables named like them.
- Manual: background chapter 9, Windows folders and environment variables; reference sections Source format and Windows names.

## [0.18.0] - 2026-10-01

### Added

- A signed MSIX package that holds programs gets `AppxMetadata/CodeIntegrity.cat`, as Windows' own signer adds it: a catalog of the programs' hashes (SHA-1 and SHA-256, computed as Windows computes catalog hashes), signed with the package's key, with the package full name; its hash goes into the signature (AXCI). Bundles carry it in their packages. `verify` checks it as before.
- SHA-1, for catalog member names only (never for a signature).

## [0.17.0] - 2026-10-01

### Added

- MSIX names in several languages: `display-name-xx`, `description-xx` in `[msix-app.*]`, and `display-name`, `display-name-xx`, `publisher-display-name-xx` in `[msix]` (`xx` as in `[ui]`). The manifest refers to them as `ms-resource:` names and lists the languages.
- MSIX logos in several scales: `Logo.scale-100/125/150/200/400.png` next to a logo (the logo itself counts as scale 100), each checked for its size.
- Both go into `resources.pri`, written in the layout of Windows SDK's makepri.exe (checked byte for byte against it but for one check value, and read back by makepri and by Windows); a package without them has none, as before.

## [0.16.0] - 2026-10-01

### Added

- Chains: a source with `[chain]` (name, manufacturer, version, arch, elevate) and `[chain-package.ID]` tables (source = an .msi, properties, vital) builds `setup.exe`: rubrapack's own small bootstrapper with the packages and a manifest appended. It checks every package's SHA-256, installs them in order (skipping installed ones, stopping at a failing vital one), asks for elevation once, and takes `/quiet`, `/passive`, `/uninstall` (last first) and `/log`. `--key` signs it; `inspect setup.exe` lists the packages and `extract setup.exe` takes them out.
- The bootstrapper is built reproducibly for x64, x86 and arm64 (`nob parts`, resources/bin/rubrapack_setup-*.exe) like the helper DLL.

## [0.15.0] - 2026-10-01

### Added

- LZX compression: `compress = "lzx"` (window 2^21) or `"lzx:15"` .. `"lzx:21"`, also `--compress lzx:N`. Typically 5% smaller than MSZIP for programs and 20% for text; one processor, about 4 MB a second. Windows' expand.exe and msiexec unpack the cabinets.
- Reading LZX cabinets (every block type, E8 translation): `extract`, `inspect`, `lint` and `patch` read packages whose cabinets another tool compressed with LZX.

## [0.14.0] - 2026-10-01

### Added

- `rubrapack patch <base.msi> <target.msi> -o <out.msp>`: a Windows Installer patch that updates an installed base to the target in place - the rows that differ, the new and changed files whole in a cabinet of their own - in the layout Microsoft's MsiMsp.exe writes (a product transform and a patch transform as substorages, MsiPatchMetadata and MsiPatchSequence). For a small update or minor upgrade: the same product and upgrade code, the same first two version numbers, embedded cabinets, no file or component removed (else RP0013). `--patch-code`, `--family`, `--no-removal`.
- `rubrapack inspect <file.msp> --base <base.msi>` lists a patch's tables and both transforms.
- The compound file writer writes substorages.

## [0.13.0] - 2026-10-01

### Added

- `rubrapack transform <base.msi> <target.msi> -o <out.mst>`: a Windows Installer transform, the rows that turn one package into the other (inserted, changed, deleted; tables added or dropped; binary cells as streams), in the layout msi.dll's `MsiDatabaseGenerateTransform` writes, with the summary information that names both packages. `--validate` chooses what Windows checks before applying it (default `product-code,upgrade-code`; `language`, `platform`, `none`). Changed files, tables whose columns differ and changes past a table's 16th column are refused (RP0013).
- `rubrapack inspect <file.mst> --base <base.msi>` lists a transform's rows; `--summary` shows its summary information.

## [0.12.0] - 2026-10-01

### Added

- Merge modules: `[merge.ID]` with `source` (an `.msm`), `dir` and `feature` merges a module's tables into an MSI - its folders under `dir`, its components in `feature`, its sequence rows by number or by BaseAction/After, its cabinet as a Media row and stream of its own. Standard actions the merged tables need are added when the package lacks them. Configurable modules and modules with non-ASCII text in another code page than UTF-8 are refused (RP1517).

## [0.11.0] - 2026-10-01

### Added

- `.appinstaller` files: `[msix] appinstaller-uri` and `package-uri` make `build` write `<output>.appinstaller` beside a `.msix` or `.msixbundle` (MainPackage or MainBundle, `OnLaunch` with `update-hours`, and `update-prompt`, `update-blocks`, `update-background`). Windows installs from it and keeps the package up to date from those addresses.

## [0.10.0] - 2026-10-01

### Added

- `[msix-extension]` kinds `com-server` (a COM class served by a program or a DLL: `file`, `class`, `args`, `threading`), `toast` (the notification activator: `class`, `file`, `args`, default `-ToastActivated`) and `context-menu` (an Explorer context menu verb handled by a DLL: `file`, `class`, `types`, `verb`). They become `com:ComServer`, `desktop:ToastNotificationActivation` and `desktop4:FileExplorerContextMenus`.

## [0.9.0] - 2026-10-01

### Added

- `[service.*]` goes into an MSIX as a packaged service (`desktop6:Service`, capabilities `packagedServices` / `localSystemServices`); needs `min-version = "10.0.19041.0"`. Before, it had to be `msi-only`.
- `[msix-extension]` kind `firewall`: `direction`, `protocol`, `ports`, `profile`, `file` - a Windows Firewall rule while the package is installed (`desktop2:FirewallRules`).

## [0.8.0] - 2026-09-30

Packages pass Microsoft's ICE validation (darice.cub) with one reviewed exception (ICE52). Nothing
changes in what an installation does.

### Added

- `_Validation` table in every package (ICE03): a row per column of every table, from the column descriptions on Microsoft Learn.

### Changed

- Every shortcut has a component of its own keyed by an HKCU value under `Software\<Manufacturer>\<Product>\Shortcuts`, and targets `[<folder>]<file>` (ICE43, ICE57, ICE69). Packages built by 0.7.1 upgrade with every shortcut kept.
- Language actions of multilingual dialogs get sequence numbers of their own (ICE82); the language page's buttons set `RPLANGUAGEUI`, which has a Property row (ICE34). `RPLANGUAGE` works as before.

## [0.7.1] - 2026-09-30

### Changed

- `[action] check` draws warning RP1318: it has no effect yet (it was accepted silently).
- The RP0011 message for a package with external cabinets no longer ends with an internal design reference.

### Fixed

- `lint <file.msi> --strict` exited 0 when every finding was a warning of its own kind (`RP2105`, text not in NFC); it now fails with exit code 5, as `lint <src.toml> --strict` and `lint --previous --strict` do.

### Documentation

- The manual is rebuilt as a book to learn from, in English and Korean: Part I, a tutorial of 19 chapters from a first installer to signing, MSIX bundles, inspection and automation, which uses every source key and command-line option, with dialog pictures taken on Windows; Part III, background knowledge (bits and hex, numbers and bit flags, text encodings and normalization, GUIDs and hashes, compression, files inside a file, tables and keys, keys and certificates); Part IV, a worked example in each format chapter made from the tutorial's own packages. The Reference's Getting started points into the tutorial.
- Book builder: figures (`![caption](path)`), emphasis before Korean particles, and an error for code fences indented into lists.
- Corrected: `RPLANGUAGE=` preselects the language on the language page; it does not skip the page.

## [0.7.0] - 2026-09-30

### Changed

- Source files are named `*.toml` by default: they are TOML (a strict subset), so editors, GitHub and AI assistants recognise them. `new` writes `app.toml`; `build`, `lint` and `edit` take any name, and `.rpk` files keep working (`new app.rpk` still writes `app.rpk`).

### Fixed

- `new other.toml` wrote `other.toml.rpk`; a name ending in `.toml` or `.rpk` is now the file written.

## [0.6.0] - 2026-09-30

### Added

- `rubrapack edit <file>.rpk`: a menu of the same questions as `new`, with the current values as defaults - name, manufacturer, version, architecture; install folder and scope; dialogs, license, Korean dialogs; optional parts; shortcuts; the file list matched to the program folder; any `table.key` - that rewrites only the values it changes and keeps every other line, comment and table. `--set table.key=value`, `--unset table.key` and `--sync` do the same without questions.
- `rubrapack new <file>.rpk` asks for the rest with the file named; over an existing file it points at `edit`.

## [0.5.0] - 2026-09-30

### Added (interactive `new`)

- `rubrapack new` (without a name, or with `-i`) asks for the product name, manufacturer, version, program folder, main program (architecture read from it), install folder, scope, optional parts (sub folders become level-2 features), dialogs, license (a LICENSE.txt/.md/.rtf nearby is offered), Korean dialogs and shortcuts, writes the source, checks it like `lint`, and prints the same answers as one command. `new <name> --dist ... --ui ...` takes those answers as options. Console input is read as UTF-16 on Windows (ReadConsoleW), so Korean names can be typed. `new <name>` alone still writes the fixed starter.

### Documentation

- README and "Getting started" show the license page and optional components (`ui = "features"`, `level`, `required`, ADDLOCAL/REMOVE) with an example that a test builds; checked on Windows 11 (optional feature off by default, added and removed from the command line).

## [0.4.3] - 2026-09-30

### Fixed (found by Microsoft's ICE rules)

- An administrative installation (`msiexec /a`) with the full UI now ends on the finished, cancelled or failed page: they were missing from AdminUISequence (ICE20).
- INI and `[remove]` components, whose key path is their folder, are listed in CreateFolder (ICE18); an INI file in a folder without files is created there.
- Packages with dialogs carry a ControlCondition table, empty if need be (ICE17 needs it).

### Tested

- `sign --key-store --machine-store` (LocalMachine\My) on Windows: signatures equal the key file's.
- Every test package through MsiVal2/darice.cub; the remaining messages are by design (manual/formats/verify.md).

### Documentation

- README (English and Korean) opens with why and where to use rubrapack: simple MSI packaging, automation and AI assistants, one file with no dependencies, plain C that builds with a compiler alone - each figure measured (binary sizes, imports, lines of code, build time, compilers).
- The manual starts with "Getting started": a first package, trying it on Windows, reading diagnostics, a CI build, and working with an AI assistant; its example is built by a test.

## [0.4.2] - 2026-09-29

### Changed (memory)

- The MSI is written straight into `<out>.rp-map` through a file mapping and renamed at the end, instead of being assembled in memory next to its cabinets: peak heap on a 200 MB payload 133 MB instead of 237 MB (MSZIP 6), 258 MB instead of 408 MB (no compression). The bytes are unchanged.

### Changed (internal)

- `src/model/ir.c` split by table kind into `ir.c`, `ir_common.c`, `ir_files.c`, `ir_tables.c`, `ir_ui.c`, `ir_check.c` and `ir_dump.c` with a private `ir_int.h`; no behavior change (every test source builds to the same bytes).
- `write_package` in `src/msi/lower.c` (about 950 lines) split into one function per group of tables (`lower_properties` ... `lower_dialogs`) over a `pkg_t` that holds the tables and what the groups share; it keeps the order in which rows are written, and the bytes.

## [0.4.1] - 2026-09-29

### Added (upgrade safety)

- `lint new.msi --previous old.msi`: errors for another UpgradeCode (RP2301) and a version not higher in its first three fields (RP2302); warnings for the same ProductCode (RP2303), a component GUID whose key path changed (RP2304) or whose bitness changed (RP2305), a component gone (RP2306), a feature gone (RP2307).
- `lint src.rpk --target msi|msix`: check a source for an MSIX (its tables, what MSIX cannot carry) without building; an MSIX-only source no longer needs upgrade-code-<arch> under lint.

## [0.4.0] - 2026-09-29

### Changed (performance)

- MSZIP blocks are compressed on every processor (`--jobs N`), with the same bytes whatever the number; each block uses the previous block of its folder as its dictionary (about 9% smaller on mixed data). Compressed packages differ from 0.3 in their bytes.
- A reproducible build compresses once: the package code is put into the first pass in place (a second pass only when the code straddles two sectors, with the same result).
- Source files are memory-mapped and hashed once; a file that changes during the build is still refused (RP1515).
- Cabinet folders split automatically before 65,535 blocks; external cabinets without cab-max-size split before 2 GiB; an embedded cabinet of 2 GiB or more is an error (RP1516) asking for cab = "external".
- Measured (200 MB, 16 processors): MSZIP 6 in 4-5 s instead of 16 s (31 s reproducible), 105 MB instead of 115 MB, peak heap 216-236 MB instead of 610 MB.

## [0.3.0] - 2026-09-29

### Added (the user's choices)

- `when = "<condition>"` on features, files, file groups, registry values, shortcuts, environment variables and INI values (a shortcut with `when` gets its own component; a feature condition turns it off at the first installation only).
- `[feature] required` (no "will be unavailable" in the tree) and `follow-parent`; Change on the maintenance page of the features set; command-line choices documented in one place.
- `[arp] icon` (the product's icon in Installed apps) and `[shortcut] icon`, from `.ico` files.
- `[ui] launch`, `launch-args`, `launch-checked`: the finished page starts the program after a first installation or an upgrade, as the user.
- The scope page for `scope = "dual"` with dialogs: Just me / Everyone, the install folder moving accordingly.
- `keep = true` on files and file groups: left at removal (Permanent).

### Changed

- `[package] icon` points to `[arp] icon`.

## [0.2.0] - 2026-09-28

### Added

- Several languages in one MSI: the dialogs are English; `[ui] languages` adds Korean or other languages, with a language page first, the automatic choice from UserLanguageID/SystemLanguageID, `RPLANGUAGE` on the command line, `text-xx` / `title-xx` / `description-xx` / `labels-xx`, `license-xx`, `name-xx`, `font-xx`, `langid-xx`. Verified on Windows 11.
- A `registry` or `dir` search may fill a dir: the install folder chosen before is remembered by the next version; a folder given on the command line wins.
- `[dir.ID] guard = true`: a first installation stops (1603) before placing any file when the folder exists with an owner other than SYSTEM, Administrators or TrustedInstaller, or is reached through a reparse point; the message is `DirGuardText`, in the chosen language. The helper DLL gained `RpGuardDirs`.

### Changed

- `[package] language = "ko-KR"` no longer makes the dialogs Korean (RP1317 warns): add `[ui] languages = ["ko"]`.
- A license shown as text uses the Korean face when it contains Hangul.
- The manual book: PDF tables fit the page (column widths from their content, code in cells may break) and look like the Proven C Book's (outer line, shaded header and key column); a contents with sections and an "In this chapter" box per chapter; the web edition takes the Proven C Book's design (sticky bar and menu panel, reading settings, contents by part, detailed contents with a heading search, subset web fonts).

## [0.1.0] - 2026-09-28

First public release.

### Added

- Project bootstrap, MIT license, clean-room source policy.
- P0 scaffold: self-contained `nob.c` (host and `--target=win64`, `--sanitize`), vendored proven_c_lib v0.1.1, `rubrapack version` and `help`, strict UTF-8/UTF-16 conversion, resource limits and checked size arithmetic, one-line diagnostics with exit codes, Windows `wmain` entry and console/pipe output.
- P1b: compound file reader/writer (v3 and v4), MSI database reader/writer (string pool with long strings and 3-byte references, system tables, sorted rows, binary streams), summary information reader/writer, byte-exact IDT export, and `rubrapack inspect <file.msi> [table|--summary|--files|--streams]` (summary dates printed in UTC).
- P2 (first slice): `.rpk` sources (strict TOML subset) and `rubrapack build <src.rpk> -o <out.msi>`: features, folders, files, per-file components with deterministic GUIDs, MD5 file hashes, stored embedded cabinet, major upgrade and downgrade refusal, ASCII summary, `--reproducible`, `-D`, `--arch`.
- P2 (rest): MSZIP cabinets with our own deflate encoder, PE machine type and version resource (File.Version/Language), `[files.*]` globs, `[folder.*]` (with `keep`), feature trees, per-architecture upgrade families (`upgrade-code-<arch>`), `--compress`, basic lint before every write (RP2001-RP2015, exit code 5), RP1514 for names that do not fit `SHORT|Long` in 255 UTF-16 units. Verified on Windows 11: x64 and x86 install, repair, upgrade, downgrade refusal, rollback of a failed upgrade, feature levels, kept folder, side-by-side architectures, uninstall; Windows and Linux builds byte-identical.
- P4 (first slice): built-in dialog sets `ui = "basic" | "minimal" | "installdir" | "features"` in Korean and English, `license` (.txt/.md converted to RTF, .rtf as is; Next disabled until accepted), `[ui] install-dir` and `banner`, `[ui-text.ID]` overrides, our own warning icon; every built dialog's tab order is checked (RP0010). Author pages `[dialog.ID]` / `[dialog-control.ID]` (text, checkbox, edit, radio, combo) placed in the built-in flow, their properties made secure. Verified on Windows 11 by driving the dialogs with keys.
- P5: `rubrapack lint <src.rpk|file.msi> [--strict]` - sources without writing, and packages made by any tool (errors only for what stops an installation, warnings otherwise); dialog rules RP2101-RP2104 learned in P4.
- P5: `rubrapack extract <file.msi|file.cab> -d <new dir>` - the installed layout from embedded, external or split cabinets and uncompressed source trees, sizes and MsiFileHash checked, hostile names and case collisions refused before anything is written, entry/byte limits; identical results on Windows.
- P5: `rubrapack new [msi] <name>` (a starter source with a fresh upgrade code), `rubrapack guid [--from <text>]` (random v4, or the documented UUIDv8 derivation), `inspect --files` with version, language and MD5, `inspect <file.cab>`.
- P5: own Unicode NFC (tables generated from UCD 17.0, passes the whole NormalizationTest.txt); `build --nfc` puts folder, file and shortcut names in NFC, lint warns about text not in NFC (RP2105); verified on Windows that it does not normalize names itself.
- P5: reproducibility rules checked (any folder, any option order, SOURCE_DATE_EPOCH, no time/path/host/user in an MSI), one snapshot of each source file (RP1515), and a check (fresh clone of the public HEAD makes the same bytes).
- P6: own SHA-384/512, HMAC, PBKDF2, constant-time AES and RSA (CRT, blinding, check after signing), DER/BER, X.509, PEM/PKCS#8/PKCS#12 key files; Authenticode for PE files and MSI packages matching Windows' signer byte for byte (the MSI digest and MsiDigitalSignatureEx worked out against it); `rubrapack sign`, `rubrapack verify`, `build --key`; external cabinets refused unless --allow-unsigned-cabs. Windows reports rubrapack-signed files as Valid. ECDSA P-256/P-384 (RFC 6979) ported and vector-tested; parser fuzzing.
- P7: RFC 3161 timestamps (`--timestamp`, HTTP and our own TLS 1.3, proxies) on PE, MSI and MSIX signatures; Windows validates them after the certificate expires.
- P8a: single unsigned MSIX packages from the same source (ZIP64 and block map as Windows' packaging API writes them); inspect/lint/extract read MSIX.
- P8b: REGF registry hives (Registry.dat, User.dat), virtual file system, several applications per package, bundles for several architectures (`--arch x64,x86,arm64`), `[assoc]`, `[protocol]`, `[msix-extension]` (execution alias, startup task), desktop shortcuts and shared fonts in MSIX; file types and URL schemes in MSI.
- P9: MSIX and bundle signing (AppxSignature.p7x as Windows' signer writes it), ECDSA P-256/P-384 for PE, MSI and MSIX, PKCS#11 tokens (`--pkcs11`), the Windows certificate store through NCrypt (`--key-store`), `keys list`.
- Documentation: the Korean pair of the manual (`manual-ko/`), `README-ko.md`, and the manual as a book - PDF and web, English and Korean - published on GitHub Pages.

### Changed

- Version 0.1.0 (was 0.0.1); a key-loading error message no longer quotes a PEM header literally.

### Deprecated

### Removed

### Fixed

### Security
