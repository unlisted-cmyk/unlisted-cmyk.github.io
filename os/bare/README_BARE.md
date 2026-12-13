# Log- bare metal: escribir un sistema operativo en Log-

`logl --bare` compila un programa **Log-** a un kernel x86-64 que arranca solo, sin Linux debajo
(BIOS/GRUB → modo largo → tu código). El kernel, los drivers y la shell son código Log-.

```
./logl --bare os/bare/examples/minios.log- --build -o minios_os
qemu-system-x86_64 -kernel minios_os/kernel32.elf -serial stdio -m 128
```

Salida de `--build`: `kernel.elf` (64 bits, para GRUB), `kernel32.elf` (para `qemu -kernel`) y `os.iso`
(si hay `grub-mkrescue`). Necesita `gcc` x86-64 y binutils (`objcopy`).

## Dónde arranca

| Destino | Cómo |
|---|---|
| QEMU | `qemu-system-x86_64 -kernel kernel32.elf -serial stdio -m 128` |
| QEMU/VirtualBox/VMware con ISO | arrancar `os.iso` (GRUB, multiboot) |
| PC real (BIOS o CSM) | `sudo dd if=os.iso of=/dev/sdX bs=4M` (¡borra el pendrive!) |

Vídeo: con GRUB usa el framebuffer de 32 bpp que GRUB deja puesto; en QEMU/VirtualBox sin GRUB usa la tarjeta
Bochs/BGA (el modo lo fija `Screen:Resolution`). Sin ninguno, hay consola en modo texto VGA. Todo lo que se imprime
con `Print` sale también por el puerto serie COM1.

## Qué soporta (subconjunto de Log-)

* `Var` con tipos `u8 u16 u32 i32 f32 f64 str`, arreglos (`Size`/`Fill`/`List`, tamaño constante), `Set` (con `Index`).
  Los números se truncan al tipo igual que en el intérprete. `str` = hasta 255 caracteres.
* `If/ElseIf/Else`, `While`, `Repeat`, `For:i(a,b,paso)`, `Loop`, `Switch/Case/Default`, `Break`, `Continue`.
* `Def:nombre(a,b)` y `Call:nombre(x,y)("Into;v")` (parámetros numéricos, recursión permitida). `Return`, `Stop`, `Panic`.
* `Print("texto {expr}")`, `Text;` con `{}` y métodos de texto: `.length .slice() .charCodeAt() .includes() .indexOf() .trim() .toUpperCase() .toLowerCase()`.
* `Math.floor/ceil/round/trunc/abs/sqrt/pow/min/max/sign/clamp` y bits: `bit lo32 hi32 rol ror bswap popcount clz ctz wrap8/16/32 sext8/16/32`.
* Hardware:
  * `Port:In("Port;..","Size;8|16|32","Into;v")`, `Port:Out("Port;..","Value;..","Size;..")`
  * `Ram:Read/Write("Addr;..","Size;1|2|4|8",...)`, `Ram:Alloc/Free`, `Ram:Copy("From;","To;","Len;")` (direcciones reales, mapa 1:1 de 4 GB)
  * `Cpu:Id("Leaf;..","Eax;a","Vendor;s","Text;s")`, `Cpu:Tick("Into;v")`, `Cpu:Halt`, y solo en bare: `Cpu:Reset`, `Cpu:Poweroff`
  * `Irq:Set("N;..","Call;fn")`, `Irq:Timer("N;..","Ms;..")` (periódico, 1 kHz de resolución), `Irq:Raise`, `Irq:Enable/Disable`.
    Excepciones de CPU (vectores 0–31) sin manejador imprimen el vector, RIP y CR2 y detienen la máquina.
  * `Screen:Resolution("Set;W;H")`, `Clear`, `Pixel`, `Rect`, `Line`, `Circle`, `Text` (fuente 8x16), `Show`; colores `Color;r;g;b`, `#rrggbb` o nombre.
  * `Sound("Freq;..","Ms;..")` (altavoz del PC).
  * Eventos: `On:Key("Down"|"Up")` (variable `key`: `a`, `Enter`, `Backspace`, `ArrowUp`…; diccionario `keys['a']`),
    `On:Mouse("move"|"down"|"up")` (variables `mx my mb`; ratón PS/2), `On:Timer("Every;ms")`.
  * `Wait("ms;..")`, `Wait("press")`, `Wait("until;cond")`.

Lo que necesita un sistema operativo debajo (`Os:`, `Lib:`, `Net`, `File`, `Task`, `Pin`…) se rechaza con un mensaje claro.

## Mezclar con otro código

```
./logl --bare mi_os.log- --with disco.c --with arranque.S --build
```
En Log-: `Call:C:nombre(a,b)("Into;r")` llama a `double c_nombre(double a, double b)` escrita en C o ensamblador
(los archivos se copian como `ext_*` y se compilan/enlazan solos). Así puedes escribir un driver difícil en C y el resto del SO en Log-.

## Diferencias con el intérprete (conocidas)

* Los números no enteros se imprimen con hasta 9 decimales (`0.1+0.2` → `0.3`; el intérprete imprime 17 cifras).
* `a && b` / `a || b` exigen que ambos lados sean booleanos o ambos números (el intérprete admite mezclas).
* `Call:` es una sentencia (igual que en el intérprete); no hay llamadas a funciones dentro de expresiones.
* Sin arreglos de `str`, sin concatenación con `+` (usa `Text;{a}{b}`), sin `Math.sin/cos/log` (no hay libm), `pow` solo con exponente entero o 0.5.
* Un programa sin `Loop` ni manejadores termina con `[end]` y apaga la máquina (ACPI).

## Estado de las pruebas

* Probado aquí: generación de C, compilación y enlace freestanding con gcc, cabecera multiboot válida, y la salida
  del runtime "hosted" coincide con la del intérprete en `tests/b01…b05` (`bash tests/run.sh ./logl`).
* **No probado todavía**: el arranque real en QEMU/VM/PC (este entorno no tiene QEMU). Para probarlo:
  `sh os/bare/test_boot.sh ./logl` (o el workflow `bare.yml`). Teclado/ratón/vídeo en hardware real pueden necesitar ajustes
  (solo PS/2, sin USB; solo arranque BIOS/CSM o GRUB-EFI con multiboot).

## Mapa de memoria

Kernel en 1 MiB; pila de 64 KiB; heap desde el fin del kernel hasta el final de la RAM que informa el multiboot;
0–4 GB mapeados 1:1 (los 3–4 GB sin caché, para MMIO/framebuffer); tablas de páginas de 2 MiB.

## Log OS: the real interpreter on bare metal (windows, editor, games)

`sh os/bare/build_os.sh [dir]` builds a bootable kernel that runs **logl.c itself** (not a second interpreter) on top of `libk`, a small C library
(`os/bare/libk`: memory, printf/scanf, x87 math, RAM file system, cooperative threads, time ...). The interpreter's window system draws straight on the
framebuffer and reads the PS/2 keyboard and mouse (`NB_BARE` backend in logl.c). The supervisor (`os_kernel.c`) runs one program at a time; each run starts
from a snapshot of the interpreter's data.

* Desktop (`osfs/apps/desktop.log+`, written in Log+): list of programs, **Ejecutar / Editar / Nuevo / Borrar / Apagar**, text editor with syntax colours,
  **Guardar** and **Guardar y ejecutar**. Your programs live in `mis/` (RAM disk: they are lost when the machine is switched off).
* Games (`osfs/games/*.log+`): snake, pong, breakout, dibujo. Add yours there and rebuild.
* **F12** stops the running program and returns to the desktop. **Ctrl+Alt+Del** reboots.
* QEMU: `qemu-system-x86_64 -kernel logos-kernel32.elf -m 512 -vga std`  (or boot `logos.iso`; VirtualBox: type Other/Unknown 64-bit, 256 MB+, ISO as CD).
* Test: `sh os/bare/test_os.sh` (boots in QEMU, drives the mouse, checks the screen). Libk alone is tested on Linux: `sh os/bare/libk/test_host.sh logl.c out/logl-k && bash os/bare/libk/run_libk.sh out/logl-k`.

### Speed and disk (v2.6)
* The cursor is drawn by the kernel straight on the screen (it follows the mouse even while the interpreter is busy), only the pixels that changed are written to the framebuffer, and mouse moves are merged.
  The GRUB menu offers **640x480 (smoothest)**, **800x600 (default)**, **1024x768** and a *safe mode* (no resolution requested from GRUB). Under emulation (UTM on an iPad) use 640x480 or 800x600.
* **Disk**: add an empty **IDE** disk to the VM (VirtualBox: IDE controller; UTM: machine *Standard PC (i440FX + PIIX)* and a drive with interface *IDE*; QEMU: `-drive file=disk.img,format=raw,if=ide`).
  Everything saved under `mis/` and `datos/` is written to it and comes back after a reboot. A disk that already has other data is never touched. (SATA/AHCI, which is what the Q35 machine uses, is not supported yet.)
* libk's store (`libk/lk_store.c`) is tested on Linux with a file as the disk: `LIBK_DISK=disk.img out/logl-k program.log+ --root / --allow-all`.
