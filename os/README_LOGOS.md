# LogOS — un sistema operativo escrito en Log

El intérprete de Log arranca como **PID 1** (`/init`) sobre un kernel Linux mínimo y todo lo demás
(red, discos, procesos, escritorio) es código Log. Corre en QEMU/VirtualBox/VMware y en un PC real (USB).
No es un kernel desde cero: el kernel es Linux, el sistema operativo "de usuario" es Log.

## Probarlo
    sudo apt install musl-tools busybox-static cpio qemu-system-x86 bc flex bison libssl-dev libelf-dev xz-utils
    bash os/kernel/build_kernel.sh          # kernel mínimo  -> os/out/vmlinuz
    BUSYBOX=/bin/busybox bash os/build_os.sh # imagen        -> os/out/logos-initramfs.gz
    bash os/run_qemu.sh gui                  # escritorio en QEMU (o: serial)
    bash os/test_boot.sh                     # prueba de arranque automática
    bash os/make_iso.sh                      # ISO BIOS+UEFI -> os/out/logos.iso (VM o `dd` a USB)
Todo eso también lo hace el workflow `.github/workflows/os.yml` (Run workflow).

## Cómo arranca
1. El kernel ejecuta `/init` (= `logl`). Como es PID 1 entra solo en **modo init**: monta `/proc /sys /dev /tmp /run`,
   abre la consola, levanta `lo`, cosecha procesos huérfanos y da todos los permisos (`--allow-all`, `--hw`).
2. Ejecuta el programa de arranque: `logl.init=/ruta` en la línea de comandos del kernel, o `/init.logall`, `/init.log+`, `/init.log-`.
   (este repositorio trae `/init.log+`, que configura red/disco y abre `/apps/desktop.log+`.)
3. Cuando el programa termina: `logl.exit=poweroff|reboot|halt|repl` (por defecto apaga si salió bien y abre una consola de recuperación si falló).
4. Con framebuffer (`/dev/fb0`) y teclado/ratón (`/dev/input`) usa la ventana nativa en modo **kiosco** (sin barra), sin X11.
Para probarlo sin kernel: `logl --init programa.log+` (con `unshare --pid --fork --mount --uts --net` para aislarlo; **sin `--net` tocaría la red real**).

## Nuevos comandos (todos pedían un permiso: `--allow-os` / `--allow-ffi`; `--allow-all` e init los incluyen)
**Procesos (cualquier lenguaje)**
- `Os:Run("Cmd;git";"Arg;status";"Dir;/repo";"Env;K=V";"In;texto";"Timeout;5000";"Merge;1";"Into;r")` → `r.code r.out r.err r.ok r.timeout r.pid`
  (`"Shell;linea"` la pasa a `/bin/sh -c`; `"Cmd;ls -l /"` también separa los argumentos).
- En segundo plano: `Os:Spawn("Id;x";"Cmd;python3";...)`, `Os:Write("Id;x";"Text;hola";"Nl;1")`, `Os:Read("Id;x";"Timeout;ms";"Into;t";"Stream;err")`,
  `Os:Alive`, `Os:Wait("Id;x";"Timeout;ms";"Into;codigo")`, `Os:Kill("Id;x";"Sig;TERM")`, `Os:Close` (cierra su stdin), `Os:Forget`, `Os:List`.
**Sistema (Linux)**: `Os:Mount("Src;/dev/vda";"Target;/data";"Type;ext4";"Opts;ro";"Mkdir;1")`, `Os:Umount`, `Os:Reboot`, `Os:Poweroff`, `Os:Halt`
(solo si eres PID 1 o con `"Force;1"`), `Os:Hostname`, `Os:Uname`, `Os:Info`, `Os:Time("Set;unix")`, `Os:Sync`,
`Os:Ip("If;eth0";"Addr;10.0.2.15";"Mask;255.255.255.0";"Gw;10.0.2.2";"Dns;10.0.2.3")`, `Os:Symlink`, `Os:Chmod`, `Os:Mknod`, `Os:Env`, `Os:Pid`.
**Librerías C**: `Lib:Open("Path;libm.so.6";"Id;m")` (`Path;self` = libc), `Lib:Call("Id;m";"Fn;pow";"Sig;dd>d";"Arg;2";"Arg;10";"Into;r")`,
`Lib:Sym`, `Lib:Str`, `Lib:Copy` (a la RAM emulada), `Lib:Close`. Tipos: `i l d s p b` (b = dirección de la RAM emulada); resultado `i l d s p v`.
**Módulos**: `Import` ahora busca también en `LOGL_PATH` (carpetas separadas por `:`) y en `<carpeta de logl>/lib`.
Los hilos (Task, eventos) usan 8 MB de pila, lo que arregla los cierres en builds estáticos con musl.

## Límites conocidos (sé honesto con esto antes de usarlo)
- Sin kernel propio: Linux sigue debajo (reemplazarlo es otro proyecto: bootloader + kernel en C/ASM).
- La imagen y el arranque en QEMU **no se pudieron probar en la máquina donde se escribió** (sin QEMU ni kernel); sí se probó el mismo rootfs con `chroot`+PID namespace.
  Es lo primero que debe revisar el CI (`os.yml`). El `.config` del kernel (`os/kernel/logos.config`) puede necesitar ajustes para tu hardware.
- Red: IP estática (QEMU/VM por defecto). **No hay DHCP** todavía, así que en una red real hay que fijar la IP a mano.
- Teclado de framebuffer: distribución US. Sin sonido salvo en Windows. Sin copiar/pegar con el sistema.
- `Os:` no existe en Windows (salvo error claro); `Lib:` solo x86-64/ARM64 POSIX, hasta 6 enteros/punteros y 8 doubles, sin callbacks ni varargs (printf).
  Un `Lib:Call` mal hecho puede cerrar el programa; por eso exige `--allow-ffi`.
- `Lib:` en builds estáticos con musl no puede abrir librerías (dlopen no existe); usa glibc dinámico o estático-glibc.


## Log- sobre hardware desnudo (sin Linux)

Ver `os/bare/README_BARE.md`: `logl --bare programa.log- --build` compila Log- a un kernel x86-64 que arranca solo (QEMU/VM/PC). Ejemplo: `os/bare/examples/minios.log-`.
