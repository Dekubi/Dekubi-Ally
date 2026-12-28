# Dekubi Ally v2.0.4

A Linux performance update.

### 🐧 Linux: faster on handhelds
- **Built with Clang, like the Windows version:** the Linux version used a different compiler that broke one of Fritchii's main speed-ups that Dekubi uses (JIT block chaining), so it had been switched off on Linux. It is back on.
- **Tuned for the target handhelds:** the Linux version is tuned for the AMD handhelds (Steam Deck, ROG Ally, Legion Go) and still runs on MSI Claw and any PC with AVX2.

### Windows
No changes in behaviour from 2.0.3.

## Downloads
| File | For |
|---|---|
| `Dekubi_Ally_v2.0.4_Windows_x64.zip` | Windows 10/11 (x64). Needs the Microsoft Visual C++ Redistributable (x64). |
| `Dekubi_Ally-v2.0.4-linux-x86_64.AppImage` | Linux x86_64. Updates itself. |
| `Dekubi_Ally-v2.0.4-linux-x86_64.tar.gz` | Linux x86_64, as a plain folder (updated by hand). |

The download packages contain no shader caches and no user data.

**Auto-update:** Dekubi 2.0.3 and earlier versions back to 1.1.5 offer this update by themselves.
