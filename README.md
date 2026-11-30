# Nini

Nini is a lightweight, keyboard-driven terminal text editor written in C for Windows. It provides basic text editing, file management, scrolling, and text search through the Windows console.

## Features

- Open an existing file or create a new one
- Insert and delete characters and lines
- Split lines with Enter and join lines with Backspace or Delete
- Insert indentation using spaces with Tab
- Navigate with arrow keys, Home, End, Page Up, and Page Down
- Scroll vertically and horizontally
- Search text with Ctrl+F, including next/previous match navigation
- Save with Ctrl+S
- Save As when editing an unnamed buffer
- Warn before quitting with unsaved changes
- Use a temporary file when saving before replacing the target file
- Restore the console input/output modes and terminal screen when exiting

## Requirements

- Windows 10 or later with Windows Console virtual-terminal support
- GCC with MinGW-w64, or another compatible C compiler

## Build

Open a terminal in the project directory and run:

```bash
gcc -std=c11 -Wall -Wextra -Wpedantic -O2 Nini.c -o Nini.exe
```

## Run

Open an existing file:

```bash
Nini.exe example.txt
```

Start with an empty buffer:

```bash
Nini.exe
```

## Keyboard Shortcuts

| Key | Action |
| --- | --- |
| Ctrl+S | Save |
| Ctrl+F | Search |
| Ctrl+Q | Quit; repeat the shortcut when unsaved changes are present |
| Arrow keys | Move the cursor |
| Home | Move to the start of the line |
| End | Move to the end of the line |
| Page Up / Page Down | Move by one screen |
| Enter | Insert a line break |
| Backspace | Delete the previous character or join with the previous line |
| Delete | Delete the next character or join with the next line |
| Tab | Insert spaces to the next tab stop |
| Esc | Cancel an active search or filename prompt |

During search, use Up and Down to move between matches, Enter to finish, and Esc to cancel.

## Implementation

Nini uses the Windows Console API to read keyboard events and configure console modes. Terminal escape sequences control the alternate screen, cursor visibility, and screen rendering.

The document is stored as dynamically allocated rows. Each row maintains its original character data and a rendered representation used for display. Tabs are expanded to spaces in the rendered representation.

When a file is opened, its contents are read into a temporary row collection before replacing the current buffer. Saving writes the buffer to a temporary file in the target directory and then attempts to replace the destination file.

## Current Limitations

- Windows-only
- ASCII-only keyboard input and display
- No syntax highlighting
- No undo/redo
- No clipboard integration
- No mouse-based editing
- No multiple open buffers
- Line endings are normalized to LF when saving
- Intended for text files; binary files are not supported

## Build Status

The source has been updated to improve forward/backward search navigation and cursor behavior at the end of files. It has not been compiled or runtime-tested in this environment. Build and test it locally with the command above before treating the changes as verified.

## Author

**Parthsarthi Sharma**

GitHub: [@devparthsarthi](https://github.com/devparthsarthi)
