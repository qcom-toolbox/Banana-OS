# Using Banana OS

The desktop, its apps and the shell. Back to the [README](../README.md).

## GUI Overview (`startx`)

- The desktop takes the screen's own size (`resolution` and *Settings > Screen* change it); its wallpaper is Azure Flow until you choose another
- Taskbar: the Start button, Browser, Files and App Store next to it, a button for each window, the four virtual desktops, the network status and the clock with the date
- Start menu, Windows 7 style (the round orb on the taskbar, the Windows key or Ctrl+T): on the left the programs with big icons (Browser and Files pinned on top, then Terminal, Notepad, Task Manager and the installed apps), **All Programs** (every program A-Z, scrolls with the wheel) and the **search box** - just type: programs and files of the home folder show up as you type, Enter opens the first; on the right the user's picture (it shows the icon of the place under the pointer), *banana* (home), Documents, Pictures, Music, Downloads, Computer, Settings, Task Manager, Apps (and *Install Banana OS* on the live CD), and **Shut down** with its arrow (*Restart*, *Lock*, *Exit to the shell*)
- Desktop icons like on Windows: the icon with its name under it, straight on the wallpaper (no box behind the text, a shadow keeps it readable); every installed app gets its own icon too. Click selects, double-click opens, right-click an app's icon for *Open* / *Remove this app*
- Files - the file explorer (below)
- Browser - the web browser (below)
- Notepad - a text editor window: click to place the cursor, drag to select, double-click selects a word; Ctrl+A/C/X/V, Ctrl+S save, Ctrl+O open, Ctrl+N new, Ctrl+F find and Ctrl+G find next, right-click pastes; closing it with unsaved changes asks whether to save them
- Sheets - a spreadsheet: formulas (about 170 functions, by their English, French, German or Italian names) that follow their cells as you edit, several sheets, colors, borders, merged cells and number formats, sorting, frozen rows and columns, undo. It opens and saves `.xlsx`, `.csv` and `.tsv` files: double-click one in Files. Type `=` and click cells to point at them, drag the corner of the selection to fill, F4 for `$A$1`, F2 to change a cell, F1 for the other keys. Charts (columns, bars, lines, areas, pies, points): click a cell of the table, then the chart button or Ctrl+K; drag a chart to move it, its corners to resize it, double-click it for a title, right-click it for the rest. What an `.xlsx` has that Sheets does not show (pictures, filters, a chart's trend lines...) is named when it opens, and it asks before saving over it. Ctrl+P [prints](#printing) all its sheets, *File > Export as PDF* keeps them in a file
- Writer - letters and documents: titles and headings, fonts' sizes and colors, lists, tables, pictures, links, page breaks, finding and replacing, undo, with the pages shown as they are. It opens and saves `.docx` files (double-click one in Files) and text. Type `* ` or `1. ` for a list, Ctrl+1 to Ctrl+4 for headings, drop a picture on the page to insert it, F1 for the other keys. What a `.docx` has that Writer does not show (headers, notes, comments...) is named when it opens, and it asks before saving over it. Ctrl+P [prints](#printing), with the pages as they are on the screen; *File > Export as PDF* keeps them in a file
- Settings > Wallpaper - one of the built-in presets, or any of your own pictures
- Resizable Terminal windows with tabs, Bash by default and a shell selectable through chsh; all use the original Terminal icon
- Every window resizes from its bottom-right corner; double-click a title bar to maximize it (and again to restore)
- Copy and paste: drag over a terminal's text to select and copy it, right-click to paste it (into the shell, or whatever runs there); Notepad, the editor (Ctrl+C / Ctrl+V) and the browser share the same clipboard
- PS/2 and USB mice, Synaptics PS/2 and I2C HID touchpads all work for pointing; on touchpads: tap to click, two-finger tap for a right click, two fingers to scroll
- Touchscreens (USB, or a laptop's own): tap to click, twice for a double click; hold a finger still for a right click (or tap with two fingers); move one finger to drag, two to scroll
- On-screen keyboard: with a touchscreen, its button is on the taskbar, left of the network icon, and in the corner of the login screen. It has the keys of your keyboard layout. Tap Shift, Ctrl, Alt or AltGr, then the key; tap one twice quickly to keep it on. *Settings > Keyboard* shows or hides the button on any computer, for a mouse too
- Ctrl+Alt+Delete quits the GUI immediately, from anywhere

## The desktop: taskbar, Task Manager, right-click

- **Taskbar**: the **banana** button opens the Start menu; every open window has a button - click it to bring the window to the front, click again to minimize it (every window also has **_** minimize, maximize / restore and **x** close buttons); the right side shows the network status and the clock. Right-click the taskbar for **Task Manager**, **Show the desktop** and **Restore all windows**; right-click a window's button to restore, minimize or close it.
- **Task Manager**: *Apps & windows* (Switch to / End task, also on right-click), *Processes* (the kernel's tasks, their state, CPU use and priority - right-click one to change it), *Performance* (CPU and memory graphs, uptime, files, network, sound). Open it from its desktop icon, the Start menu, the taskbar's right-click menu, or `taskmgr`.
- **Right-click menus**: the desktop (open any app, wallpaper, exit), terminals (copy, paste, clear, new, minimize, close), Files (open, install app, play, set as wallpaper, edit, cut / copy / paste, rename, delete, properties, new folder / text file, terminal here, eject), the browser (open a link / in a new tab, save it, copy its address, back, forward, reload, copy, paste, save page, page source, Downloads folder), Notepad (cut, copy, paste, select all, find, open, save), Apps (open, details, uninstall).
- Files also takes the keyboard while it is in front: arrows (and left / right in the Icons view), Enter, Backspace (back), Delete, Ctrl+C / Ctrl+X / Ctrl+V, F2 / Ctrl+R (rename), Ctrl+N (new folder), Ctrl+F (search), Ctrl+L (address), a letter (jump to an item).

## File Explorer ("Files")

Open it from the desktop (`startx`): the **Files** icon or Start menu entry, or `files [folder]` in a terminal.

Laid out like Windows 7's Explorer:

- **Back / Forward** (round buttons; Backspace goes back), the **address bar** as a breadcrumb (*Computer > home > banana*: click a part to go there, click beside the parts - or Ctrl+L / F4 - to type a path), and the **search box** (click it, Ctrl+F or F3): the folder shows only what matches as you type, Esc clears it
- The command bar: **Organize** (cut, copy, paste, delete, rename, new text document, properties, refresh, close), **New folder** (named right away), **Open in terminal**, **Up**, and the views **Details** (Name, Type, Size - click a column heading to sort, again to reverse) or **Icons** (large icons)
- The **navigation pane**: Favorites (Downloads, the home folder), Libraries (Documents, Music, Pictures, Videos - made when first opened), Computer (the whole disk, a USB stick when one is in)
- The **details pane** at the bottom: the selected item's icon (a thumbnail for pictures), type, size, date modified and date created - or the folder's item count and total size; messages show there too
- **Dates**: every file and folder records when it was made and last changed (a folder: when something in it was added, removed or renamed; a copy keeps the original's date, like Windows). They are saved on the installed disk with the files, and USB sticks show the dates their FAT32 entries hold (and get today's date for what Banana OS writes). The Details view has a *Date modified* column (sortable)
- Icons by kind of file (pictures, songs, videos, apps, archives, programs, web pages, PDFs, source code...)
- Click selects, double-click (or Enter) opens: folders, apps (.bpk) install, songs and videos play in their app, web pages and SVG open in the Browser, pictures open in Photos, `.ttf` fonts install, programs' sources (`.py`, `.java`, `.go`, `.rs`, `.cs`, `.c`, `.cpp`, `.sh`...) open in Banana Code, text opens in Notepad; typing a letter jumps to the next item starting with it
- Right-click an item or the empty space for its menu; F2 renames, Delete deletes (twice to confirm; folders with their contents), Ctrl+C / Ctrl+X / Ctrl+V copy / move, Ctrl+N new folder, F5 refresh
- The window can be dragged by its title bar, resized from its bottom-right corner, and stacks with the terminal windows

## Web Browser ("Browser")

Open it from the desktop (`startx`): the **Browser** icon or Start menu entry, or `browser [address]` in a terminal (`browser localhost/demo.php`, `browser example.com`, `browser /home/banana`).

On a 64-bit image, a computer from 2009 or later (an x86-64-v2 processor) with at least 1 GB of memory (better 2: with 1 GB there is room for a few pages) gets **Ladybird** (https://ladybird.org): each page in its own processes, so a page that crashes closes only its tab's processes. On an installed system it is an app like the others (`/apps/ladybird`, in `pkg list`): it is copied there from the image in the background a minute after the first start of a new image (about 640 MB of disk), and runs from the image until then; the live CD or stick runs it from the image. Its window has **tabs**: Ctrl+Shift+T or the **+** opens one (Ctrl+T stays the Start menu), Ctrl+W closes it (or its **x**, or the middle button), Ctrl+Tab / Ctrl+Shift+Tab go to the next / previous, Ctrl+1..9 to one; links that open a new window open a tab, and Ctrl+N opens a window. **Ctrl+Shift+N opens a private window** (its tab strip is dark): the pages visited there are not in the history, and its cookies and what pages stored go when the last private window closes. Ctrl+L goes to the address bar; Alt+Left / Alt+Right go back and forward; Ctrl+R reloads. Characters typed with AltGr (@ on a French or German keyboard, €) and accented letters (é, à, ß...) go into the page or the address bar. Videos and sound play (`<video>`, `<audio>`: WebM, MP4, MP3, Ogg...) through the sound card. The **=** button at the end of the toolbar opens its menu: a new tab, a new window, a new private window, the last tab closed again, History (Ctrl+H), Bookmarks, Downloads (Ctrl+J), Find in page (Ctrl+F: Enter goes to the next match, Shift+Enter back, Esc ends), Zoom in / out / actual size (Ctrl + / Ctrl - / Ctrl+0; the zoom shows next to the button), Page source (Ctrl+U), Settings (search engine, privacy, autoplay, certificates...: Ladybird's own settings page) and About Ladybird. Elsewhere - and with `browser --classic` - the classic Banana Browser described below opens.

- **Files to send** in Ladybird: a page's file button opens a chooser - the places on the left, a click chooses (Ctrl for several, where the page takes them), Enter or *Open* sends, Esc cancels. The page gets the files you chose, not where they are
- Addresses: `http://` and `https://` (redirects followed, cookies kept for the session), `file:///path` (files and folder listings), `about:home` (the start page). A bare name gets `http://`, a path gets `file://`
- **<** / **>** history, **R** reload, **Hm** start page, the address bar (click it or Ctrl+L, Enter to go); scrollbar, arrow keys, space and PgUp/PgDn scroll; Backspace goes back; Ctrl+R reloads
- **Tabs**: **+** or Ctrl+N opens one, its **x** or Ctrl+W closes it, a right-click on a link (or `target=_blank`, `window.open`) opens the link in a new tab; up to 8, each with its own page and history
- **Copy and paste**: drag over the page's text to select it, Ctrl+C copies; Ctrl+V (or Paste in the right-click menu) pastes into the address bar or the focused text field
- **Right-click**: open a link (or in a new tab), save it, copy its address; back, forward, reload, copy, paste, save the page, view its source, open the Downloads folder
- **Downloads**: a link to something that is not a web page (a `.bpk` app, an archive, a program, `Content-Disposition: attachment`) is saved to `~/Downloads` - the progress and the result show in the status bar, and the page stays where it was. *Save link as* / *Save page as* always save (up to 32 MiB)
- The window resizes from its bottom-right corner (the page is laid out again for the new width); double-click the title to maximize
- HTML: a forgiving parser (missing end tags, entities, `<script>`/`<style>`), headings, paragraphs, lists, tables, links (`#anchors` too), `<pre>`, images (PNG/JPEG/GIF/BMP/static WebP), forms (text fields, textareas, checkboxes, radio buttons, selects, buttons, **file uploads** - submitted as GET, POST or `multipart/form-data`)
- CSS: `<style>`, `<link rel=stylesheet>` and `style=""`; selectors up to level 4 (`+` `~` `>` combinators, `:not()`, `:is()`, `:where()`, `:nth-child()` and friends, `:checked`, attribute operators), specificity and `!important`, custom properties (`var(--x)`), `calc()`/`min()`/`max()`/`clamp()`, `hsl()`/`rgba()`, `@media` width queries, `@supports`, `@layer`; colors, backgrounds, borders, margins/padding, widths, `margin: auto`, font size (built-in TrueType faces), bold/italic/underline, `text-align`, `display` (flex layout, explicit grid columns with fixed/percentage/fr tracks, `minmax`, numeric `repeat`, gaps and automatic rows), `position`, `opacity`, `visibility`, `white-space`
- JavaScript: Banana OS's own interpreter - `var/let/const` (with hoisting), functions, arrows, closures, classes (fields, `#private`, getters/setters, `static`, `extends`/`super`), destructuring, spread/rest, template strings (tagged too), labels, `async`/`await`, `for...of`, regular expressions (named groups, lookaround, flags `gimsuy`), Promise, Map/Set/WeakMap, Symbol, `Function()`/`eval`, and the usual String/Array/Object/Math/JSON/Date methods. **ES modules**: `<script type="module">`, `import`/`export` in all their forms, `import()`, `import.meta`, import maps; `nomodule` fallbacks are skipped
- The DOM: `document.getElementById/querySelector(All)/createElement/write`, `innerHTML`, `textContent`, `value`, `style`, `classList`, `attributes`, `appendChild`/`remove`/`insertAdjacent*`/..., events (`addEventListener`, `dispatchEvent`, `Event`/`CustomEvent`, `onclick=""` handlers: click, input, change, submit, keydown/keyup, load), `Element.prototype` and friends (polyfills work), `setTimeout/setInterval`, `requestAnimationFrame`, `fetch` and `XMLHttpRequest` (any method; bodies: text, `FormData` with files, `Blob`/`File`, `URLSearchParams`, bytes; `xhr.upload` progress), `File`/`FileList`/`FileReader`, `URL`/`URLSearchParams`, `AbortController`, `MessageChannel`, `history`, `matchMedia`, MutationObserver (asynchronous records, filters and old values; other observer types remain limited), `alert()`, `location`, `localStorage` (for the page's lifetime)
- **Uploads**: an `<input type="file">` (clicked, or `input.click()` from a script) opens *Choose a file to upload* over the page - arrows / Enter / Esc, Tab through the places; the page only ever gets to read the file you chose (its `value` is `C:\fakepath\name`, as in every browser)
- Real sites: Wikipedia, Hacker News, MDN, BBC News, Bing and catbox.moe (uploads) load with their scripts; big script-heavy apps (GitHub) partly work, within the page's memory
- Not supported: full CSS Grid (spans, named lines, explicit row tracks and auto-fit/auto-fill), web fonts, animated WebP, `<canvas>`, video, WebSockets, generators (`function*`). A script error is shown in the status bar (with the line and column) and the rest of the page still works
- Pages run in the browser's own task (an 8 MiB stack, with guard pages under it); a crash in it closes only that page (see *Latest additions*); a page gets a third of the free heap (16 to 384 MiB), and a script stops after 5 million steps

## Sound

| Driver | Devices |
|---|---|
| Intel HD Audio | ICH6 and newer chipsets, QEMU `-device intel-hda -device hda-output`, VirtualBox "Intel HD Audio"; any codec - Realtek ALC, IDT/SigmaTel, Conexant, VIA, Analog Devices |
| Intel AC'97 | ICH - ICH7, QEMU `-device AC97`, VirtualBox "ICH AC97" (its default) |
| Ensoniq AudioPCI | ES1370, ES1371 / ES1373, Creative CT5880: VMware's sound card, QEMU `-device ES1370` (the one that could be tested), Sound Blaster PCI 64 / 128 |
| USB audio | class-compliant (UAC1) headsets, USB speakers and sound cards, QEMU `-device usb-audio` - they take over while plugged in, the computer's own card plays again when they are unplugged |
| PC speaker | always: `beep` uses it when there is no sound card |

Sound is mixed into one 48 kHz 16-bit stereo stream; WAV files (PCM, 8/16-bit, mono/stereo, any rate) are converted on the fly. `play file.wav` plays in the background (`play -s` stops), `volume 60` sets the volume, `lsaudio` shows the card. Apps get sound through the SDK (`banana_play`, `banana_tone`). In Files, double-click a `.wav` to hear it.

QEMU: `-audiodev pa,id=snd0 -device intel-hda -device hda-output,audiodev=snd0` (or `-audiodev wav,id=snd0,path=out.wav` to record what Banana OS plays).


### Microphones and the Camera app

Recording comes from the computer's own input - an HD Audio mic or line-in jack, an AC'97 mic - or from a USB microphone while one is plugged in (a headset, a webcam's microphone: any rate it offers is made 48 kHz). `lsaudio` names it; `mic` listens for a second and says how loud it was, `mic level` shows a level meter, `mic record 5 memo.wav` records five seconds.

The **Camera** app shows a USB webcam live, takes photos (Space: `~/Pictures/Camera-<date>.bmp`) and records voice memos (R: `~/Recordings/Memo-<date>.wav`); M mirrors the picture. Either works without the other. `webcam` checks the camera from the shell, `webcam snap file.bmp` takes a picture, `lscam` lists its sizes. Apps use both through API version 34 (`mic`, `camera` in `banana_api.h`).

## Banana Code

`code` in a terminal, its desktop icon, or *Open in Banana Code* on a folder or a file in Files.

- **Languages** (64-bit): Python, Java, Go, Rust, C#, C++, C and Bash. *New App* asks which one, and makes a small program in `~/Projects`; F5 runs the file that is open in a terminal, compiled first when its language needs it. A language that is not installed yet: it offers to install it ([more](LANGUAGES.md)).
- **Apps for the desktop**, in C: a folder with a `banana.json` - `name`, `title`, `version`, `type` (`console` or `gui`), `sources`, optional `cflags` and `data` (files shipped with the app). *New App* (top bar, or the *Run and Build* view) makes one too, with a ready-to-run `main.c`; *Port a Program* makes one for the `.c` files of the open folder.
- **Building on Banana OS**: TinyCC is built into the editor, with the SDK's C library and headers (`/apps/code/tcc`). F7 compiles the sources and packs `build/<name>.bpk` (for the computer's own CPU; the SDK on Linux still builds packages for both); F5 also installs it and starts it - a console app in a terminal window of its own. Errors and warnings go to *Problems* (click one to jump to it) and are underlined in the editor.
- **Editing**: Ctrl+S save, Ctrl+P go to file, Ctrl+Shift+P all commands, Ctrl+F find (F3 next), Ctrl+H replace all, Ctrl+G go to line, Ctrl+/ comment, Ctrl+D duplicate a line, Ctrl+Z / Ctrl+Y undo / redo, Ctrl+B side bar, Ctrl+J panel, Shift + arrows / mouse drag / double-click to select, Tab / Shift+Tab indent, automatic indentation and closing brackets.
- **Extensions** (the squares icon): the installed ones, *Enable* / *Disable* / *Uninstall*, *Install from Folder...* (a folder with an `extension.json`, copied to `~/.bcode/extensions`). An extension's view opens on the right from its icon in the activity bar. How to write one: the comment at the top of `apps/code/ext.c` lists the messages; `apps/code/extensions/claude` is a complete example.
- **Claude**: the orange *C*. Paste an API key from console.anthropic.com once (it stays on this computer, in `~/.bcode/state/claude`, and is sent only to api.anthropic.com); choose Opus 5.5, Sonnet 5.5 or Haiku 5.5; ask with the open file included (or only the selection), or use *Explain*, *Fix build errors*, *Port to Banana OS*, *Review* - also in the command palette. Code in an answer has *Insert at cursor*, *Replace selection* and *New file* buttons.

## Wallpapers

Built-in presets, or any PNG, JPEG (baseline or progressive), BMP or GIF you put on the filesystem:

```bash
# download a picture and use it in one go (saved to ~/Pictures)
wallpaper url https://picsum.photos/id/1018/1920/1080

# or step by step
wget -O ~/Pictures/mountains.jpg https://example.com/mountains.jpg
wallpaper ~/Pictures/mountains.jpg          # fill the screen (crop to fit)
wallpaper ~/Pictures/mountains.jpg fit      # letterbox instead; also: stretch, center

wallpaper list                              # presets + your pictures
wallpaper preset "Ocean Wave"
wallpaper reset                             # back to Azure Flow
```

In the GUI, **Settings > Wallpaper** shows the presets and *Your pictures* (the last five you used, with thumbnails; the small x takes one off the list); *Browse...* picks any picture on the disk or a USB stick, and the position buttons switch between Fill, Fit, Stretch and Center. Right-click a picture in Files (*Set as desktop background*) or use *Set as wallpaper* in Photos - it shows up there too. The choice is stored in `/etc/wallpaper`, so on an installed disk it survives reboots (run `sync`, or just shut down).

Large photos are downscaled with area averaging (sharp, no aliasing) - a 3840x2160 JPEG decodes and applies in about a second in QEMU.

## Filesystem Layout

Banana OS seeds a small Unix-style root hierarchy at boot (in-memory, reset on reboot unless installed):

```
/
├── bin/
├── etc/            (motd, hostname, passwd, wallpaper; pkg/sources.list: the package repositories)
├── home/
│   └── banana/     ($HOME - shell starts here, readme.txt)
│       └── Pictures/  (your wallpapers)
├── root/
├── usr/
├── var/            (lib/pkg/lists: the repositories' package lists; cache/pkg: App Store pictures)
├── tmp/
├── dev/
├── proc/           (made when read, as on Linux: cpuinfo, meminfo, stat, uptime, loadavg, version, mounts, self/, <pid>/ ...)
└── sys/devices/system/cpu/  (each processor's topology/ and cpufreq/)
```

`/proc` is made when it is read and never saved: `cpuinfo` lists every processor thread (`processor`, with `siblings`, `core id` and `cpu cores` saying which ones share a core), `meminfo`, `stat` (each core's busy and idle time), `uptime`, `loadavg`, `version`, `mounts`, `cmdline`, `sys/kernel/hostname`, and a folder for each process (`stat`, `status`, `cmdline`, `comm`, `statm`, `exe`; `self` is your own). It is read-only. Task Manager's CPU page also shows the cores and the logical processors (threads), with a graph for each (*Show each core*).

Every path-taking command accepts absolute (`/etc/motd`), relative (`../etc`), `.`/`..`, and `~` (home) paths, just like a real Unix shell.

## Shells

Banana OS ships two shell **personas** built on one shared command engine (same builtins, same filesystem, same history) - only the prompt, banner, and a handful of bash-only builtins differ:

| | `sh` (stock, default) | `bash` (opt-in) |
|---|---|---|
| Prompt | `banana` (yellow) `@banana-os-0.5` (green) `:path$ ` | `banana@banana-os-0.5` (all green) `:path$ ` |
| `uname` / `neofetch` | reports `sh` | reports `bash` |
| Aliases, `export`/`$VAR`, `!!` | available (shared engine) | available |

Switch which persona **new** shells boot into with `chsh` - like real Unix `chsh(1)`, it only affects future sessions (new terminal windows, or the next reboot), never the one you ran it from:

```
chsh          # show the current default and this session's persona
chsh bash     # make new shells start as the bash persona
chsh sh       # switch back to the stock shell
```

Bash-flavored extras (available in both personas, since they share one engine):

- `alias [name[=value]]`, `unalias <name>` - e.g. `alias ll='ls -l'`
- `export [NAME=value]`, `unset <name>`, `env` - environment variables; `$NAME` expands inline (`echo $HOME`, `echo $SHELL`)
- `!!` - re-runs (and re-records) the previous command
- `type <cmd>` - like `which`, but alias-aware


## Users and administrator rights

Banana OS has users the Unix way: `/etc/passwd`, `/etc/group`, `/etc/shadow` (root's only) and `/etc/doas.conf`. **banana** is the first user and an **administrator** - a member of the `wheel` group, whom `doas.conf` lets act as root (`permit persist :wheel`). **root** has no login and no password (it is locked); its rights come through `doas`.

- **More users**: Settings > Users, or `adduser [--admin] <name>`. Each gets a group of its own, `/home/<name>` (theirs only, 0700) and the `users` group. `deluser`, `usermod --admin / --no-admin` (or `-aG wheel`), `lsusers`; `passwd` sets your own password (the current one is asked), `passwd <user>` someone else's (an administrator's). The last administrator always stays one.
- **Files have owners**: a user writes their home, `/tmp` (sticky: only what is theirs goes), USB sticks; the system's folders (`/bin`, `/etc`, `/apps`, `/usr`) are root's. `id`, `groups` and `whoami` say who you are.
- **In a terminal**: `doas <command>` runs it as root - your password is asked, then remembered for a while in that terminal (`doas -L` forgets it); `doas -s` a root shell; `su <user>` becomes another user (their password). The system's commands that change the system - `pkg install`, `apt upgrade`, `update`, `ifconfig eth0 ...`, `hostname <name>`, `adduser`... - ask the same way by themselves. A standard user is told to ask an administrator.
- **Rules** (`/etc/doas.conf`, the last one that fits decides): `permit nopass bob cmd reboot` lets bob run that one command as root without a password - the system's (`/bin`, `/usr/bin`, `/usr/local/bin`; or give its whole path), with a clean environment. `permit nopass bob cmd pkg args update` holds for those arguments only, `args` alone for none.
- **On the desktop**: when an app (the App Store) or Settings needs an administrator, a small window comes up in the bottom-right corner, over the others - not over the whole screen, nothing else is stopped. An administrator answers **Yes / No** (Settings > Users > Administrator prompt: *ask for the password* instead); a standard user picks an administrator and types that one's password. On a Settings page that changes the system (Network, Date & time, Startup, Apps, System update, Users) the first change asks, then the page stays unlocked while it is open.
- **How long it is remembered**: Settings > Users > *Remember it for* - every time, 1, 5 (the default), 15 or 60 minutes.
- **No password set**: an administrator with no password is never asked - so a computer used as before users (the live CD, an install that never set one) works as it always did. Installing Banana OS from the live CD needs no permission; `update` on an installed system does.
- **Logging in**: with several users, or a password, the login screen shows the users to pick (a click, Tab or the arrows); Start > Shut down > *Switch user* ends your apps and shows it again. SSH logs in any user that has a password.
- **In Files**: Files and the desktop act with your rights. Creating, renaming, deleting, pasting or dropping something your rights refuse (a system folder, another user's file) brings up the administrator prompt; once allowed, only the refused items are done again - what already worked is not copied twice, a refused copy leaves nothing half-done, and a move that copied but could not delete the original only deletes it.
- **Older apps and `/home/banana`**: apps made before users (API 34 and older) often write to `/home/banana` by name. For another user they are sent to that user's own home instead (`/home/banana/notes.txt` becomes `/home/alice/notes.txt`). Settings > Users > *Older apps: /home/banana is your own home*, or `homecompat on|off`, turns it on or off; `homecompat skip <app>` leaves one app alone (`unskip` undoes it). Apps made with SDK 35 are not redirected (set `BANANA_LEGACY=1` to test an app as an older one).
- **SSH** starts once any user has a password (`passwd`) - not only banana - and logs in as that user.
- **What it does not cover yet**: on the 32-bit kernel apps run in ring 0, so the rights are advisory there.

## Printing

On the 64-bit system, a printer on your network needs no driver: most of those sold in the last ten years understand
the same language (IPP), the one phones print with ("AirPrint", "Mopria").

**Print...** (Ctrl+P) in Writer, Sheets, Notepad and Photos, or a right-click on a PDF, a picture or a text in Files, opens
the printing window. It lists the printers it finds; choose one, how many copies, which pages, both sides or not, then
*Print*. The window follows the job until it is on paper, and says what is missing: paper, ink, an open cover.

**Printers**, in the Start menu, is the same list without a document: a test page, which printer is the usual one, and what
of yours is waiting. A printer that does not appear is added by its address, which is in its own menu.

In a terminal, `lp letter.pdf` prints, `printers find` looks for printers, `lpstat` shows what waits and `cancel` takes it
back. `doas printers add` adds a printer for everybody on this computer (`/etc/printers.conf`).

Some of the cheapest printers take no PDF, only pictures of the pages. For those, install *MuPDF* from the App Store
(`doas apt install mupdf`, no Internet needed): the printing window says so when it is the case.

What does not work: a printer on a USB cable, and one that wants a password.
So far printing has been tried on printers made of software (CUPS' test printer among them), not yet on a real one.

## Scheduled tasks

On the 64-bit system, `crontab -e` opens your table of tasks: a line for each, with the minute, hour, day of the month,
month and day of the week (`*`: any), then the command.

```text
# Every day at 20:00, a copy of the documents:
0 20 * * * rsync -a $HOME/Documents/ $HOME/Backup/
# Every ten minutes, Monday to Friday:
*/10 * * * 1-5 $HOME/check.sh
# When the computer starts:
@reboot $HOME/start.sh
```

For something to do once, `at` takes the time, then the commands, then Ctrl+D: `at 17:30`, `at noon fri`,
`at now + 2 hours`. `atq` lists what waits and `atrm 3` cancels job 3.

Tasks run as you, also when you are not logged in, as long as the computer is on. What one prints is in `mail`; a line
`MAILTO=""` at the top of the table drops it. The system's own tasks go in `/etc/crontab` and `/etc/cron.d`, with a
user's name before the command; `/etc/cron.allow` and `/etc/cron.deny` (or `at.`) say who may have any. `crond` runs them
all: its log is `/var/log/crond.log`, and `crond=no` in `/etc/rc.conf` turns it off.

## Installing to a Hard Disk (`install` / `sync`)

By default Banana OS boots from the CD/ISO every time and its filesystem is in-memory only, reset on every reboot. `install` does a real install onto a **dedicated IDE, SATA or NVMe disk** of the computer or the VM, which it erases (never the boot CD - optical drives are detected and skipped; `disks` shows what was found):

```bash
# QEMU: create a blank disk image (8 GB or more is comfortable: the system's
# image takes the first 2 GB, the rest of the disk holds the apps and your files)
qemu-img create -f raw disk.img 8G
qemu-system-x86_64 -cdrom Banana_OS.iso -m 256 -nic user,model=e1000 -drive file=disk.img,format=raw,if=ide
```

In VirtualBox or VMware, attach a blank virtual hard disk (IDE, SATA, NVMe or SCSI - there *LSI Logic*, *LSI Logic SAS* or *Paravirtual*, not *BusLogic* -, 8 GB or more) to the same VM that boots `Banana_OS.iso`. The installer says when a disk is too small.

SATA (AHCI) works the same way - in QEMU with the q35 machine, whose disk controller is AHCI:

```bash
qemu-system-x86_64 -machine q35 -m 256 -cdrom Banana_OS.iso -drive file=disk.img,format=raw,if=none,id=d0 -device ide-hd,drive=d0,bus=ide.1
```

The easiest way is the **installer** on the live CD: start the desktop and open **Install Banana OS** (or type `installer`). It shows the disk it found, asks for the keyboard layout, a password and what starts at boot (desktop, login screen, web and SSH servers), then installs with a progress bar - or, when the disk already holds Banana OS, offers to update it and keep its files. It is only on the live CD.

Or, inside Banana OS:

```
install     # copies the boot image onto the disk and writes the current filesystem to it
sync        # writes everything to the disk right away (it happens by itself within a second or so)
```

`install` works because `Banana_OS.iso` is a "hybrid" image - a CD and a disk at once, like Linux live ISOs that can be `dd`'d straight onto a USB stick: its first sector is Banana Boot's MBR, with one partition, the EFI system partition. `install` raw-copies that already-bootable image from the CD (or the USB stick) onto the target disk, with the boot loaders' `set banana_medium=live-cd` line changed to `install` (so the kernel knows which copy started), then makes the filesystem after it.

Disk layout: the first 1 or 2 GB are the **boot area** (the system's image, with room for bigger ones; its size follows the image's and the disk's), the rest is an **ext4** partition with the apps and your files. It is ext4's own format: Linux mounts it and `e2fsck` checks it. A journal keeps it whole through a power cut. Files are read when they are used, and the memory that is left is their cache. On disks with room to spare, a swap file takes over when memory runs low. `df` and *Settings > About* show how much is used. More: [the disk's format](ext4-format.md).

Once installed, the disk boots Banana OS **on its own** - drop `-cdrom Banana_OS.iso` entirely:

```bash
qemu-system-x86_64 -m 256 -nic user,model=e1000 -drive file=disk.img,format=raw,if=ide
```

Your files, settings and apps are on the disk from then on.

Started from the CD, Banana OS is always the **live** system - fresh, with nothing loaded from or saved onto an installed disk ("Running the LIVE CD" at boot and a LIVE CD badge on the taskbar).

**Updating from the Internet (64-bit):** in **Settings > System update**, *Check now* says whether there is a newer build, and *Download and install* gets it; in a terminal, `update` does the same (`update --check` only looks). You can go on working meanwhile: the new system starts at the next restart, and your files, settings and password stay. It downloads the whole image (about 1 GB), which is deleted afterwards; a download that was stopped or cut goes on from where it was. The image is the one of your kind (standard, `-mesa` or `-full`), comes over HTTPS from the [releases](https://github.com/qcom-toolbox/Banana-OS/releases) of this repository, and is used only if its SHA-256 is the published one. On an installed system the desktop also looks once a day and shows a notification when there is a new build; nothing is downloaded by itself, and a switch on the same page turns it off. The live CD does not update itself.

`/etc/update.conf` (root's) changes where it looks:

| Line | Meaning |
|---|---|
| `channel=stable` | only the release GitHub marks as *Latest*, not every build |
| `check=no` | the desktop does not look once a day (the switch in Settings) |
| `url=https://...` | another server that answers as GitHub's list of releases does |

**Updating from a CD or USB stick:** boot the new CD with the installed disk attached and type `update`. It compares the disk's system with the CD's and rewrites only the system - your files, settings and password stay. The boot area of an older install grows when the new image needs it. (`install` would erase the disk; it says so when the disk already holds Banana OS.)
