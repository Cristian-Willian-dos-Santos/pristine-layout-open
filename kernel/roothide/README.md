# pristine_roothide: filtro da listagem da raiz no kernel

Um patch para o kernel Linux que faz a listagem de **um** diretório (a raiz `/`) mostrar só uma lista
de nomes permitidos. No Pristine a raiz lista `System`, `Users` e `Program Files`; o resto (`nix`,
`etc`, `var`, `run`, `dev`, `proc`, `sys`, `tmp`, `bin`, `usr`, `home`, `root`...) continua existindo
e resolvendo por caminho, só não aparece quando alguém lista o diretório.

Licença: **GPL-2.0** (`LICENSES/GPL-2.0.txt`). O patch é parte do kernel, que é GPLv2; os arquivos
novos levam `SPDX-License-Identifier: GPL-2.0`. O restante deste repositório é GPLv3 (`LICENSE`).

## Por que no kernel

O NixOS precisa desses nomes **na raiz**: `/nix/store` está gravado em cada binário, `/bin/sh` é
chamado pelo glibc, o systemd monta em `/run`, `/dev`, `/proc`. No VFS do Linux não existe
"presente mas não listado" por montagem: se o nome está na raiz, `getdents(2)` o devolve. Mount
namespace não resolve, porque quem roda programas do Nix precisa desses nomes na raiz do próprio
namespace. Esconder no gerenciador de arquivos também não: o `ls`, o `find`, o shell e o TTY
continuariam mostrando tudo.

O que dá para mudar sem quebrar nada é o que a **listagem relata**. Todo meio de listar um diretório
(libc `readdir`, `glob`, `scandir`, `fts`, Qt/KIO/GIO, `ls`, `find`, completar com TAB, Dolphin,
Konsole ou qualquer emulador, o console de texto) termina em uma de cinco funções de `fs/readdir.c`.
O patch põe o filtro nelas. É o mesmo desenho do GoboHide, do GoboLinux.

## O que muda e o que não muda

Muda: o que `getdents`, `getdents64` e `readdir` (legado e `compat`) devolvem para a raiz.

Não muda, de propósito: `open`, `stat`, `chdir`, `execve`, `readlink` e qualquer resolução de caminho.
**Não é controle de acesso**: quem digita `/nix/store` entra.

Também **não** é filtrado, e quem usar o patch precisa saber:

| Meio | Situação |
| --- | --- |
| `/proc/PID/mountinfo` | lista pontos de montagem, não entradas de diretório |
| `st_nlink` de `/` | em ext4 revela quantas pastas existem; em btrfs é fixo |
| `inotify` / `fanotify` | avisam quando um nome é criado |
| ioctls de árvore do btrfs (só root) | leem os itens do diretório direto da árvore, sem passar por `getdents` |
| NFS e SMB servidos pelo kernel (nfsd, ksmbd) | usam funções de preenchimento próprias e listam o diretório real. Samba em espaço de usuário usa a libc e é filtrado |
| Ferramentas que listam `/` (backup, `find /`, `du /*`, `updatedb`, antivírus, Filelight) | veem só os nomes permitidos; rode-as no grupo de isenção |

## Como funciona

* **Onde.** As cinco funções de preenchimento (`filldir`, `filldir64`, `fillonedir` e as duas
  `compat`) perguntam ao filtro duas vezes: uma por chamada (este é o diretório filtrado e quem chama
  está sujeito a ele?) e uma por entrada (este nome é permitido?). Quem usa `iterate_dir()` dentro do
  kernel (nfsd, exportfs, overlayfs) tem as próprias funções e vê o diretório real.
* **Qual diretório.** Reconhecido pelo **dentry**, não pelo texto do caminho. Por isso outro mount
  namespace, um bind mount de `/`, `/proc/PID/root` e um `chroot` em `/` também mostram a raiz
  filtrada. A raiz de um container ou de um sandbox (bubblewrap, Flatpak) é outro dentry e não é tocada.
* **Custo.** Desarmado, é um desvio que o kernel remove (static key). Armado, uma leitura RCU da
  configuração por chamada e uma busca em no máximo 32 nomes por entrada.
* **Estado.** Uma configuração imutável publicada por RCU: quem lê nunca vê uma configuração pela
  metade. A configuração guarda um `struct path` da raiz; por isso é preciso **desarmar** antes de
  desmontar a raiz ou de um `soft-reboot` (o serviço do Pristine faz isso ao parar).
* **Isenção.** Quem tem o grupo `exempt_gid` (pelo `fsgid` ou por qualquer grupo suplementar) vê a
  listagem real. **O root não é isento**: o objetivo é consistência em todos os meios.

## Interface

Tudo em `/sys/module/pristine_roothide/parameters/`. Escrever exige `CAP_SYS_ADMIN`.

| Parâmetro | Função |
| --- | --- |
| `path` | diretório a filtrar, resolvido na raiz de quem escreve (padrão `/`). Escreva depois de a raiz real estar montada: no começo do boot `/` ainda é o initramfs. |
| `visible` | nomes que continuam listados, separados por `/` (que não existe em nome de arquivo): `System/Users/Program Files`. `.` e `..` sempre aparecem. No máximo 32 nomes de até 255 bytes. |
| `exempt_gid` | gid cujos membros veem a listagem real (`-1`: ninguém). |
| `enabled` | `1` resolve `path` e arma; `1` com o filtro armado resolve de novo (um soft-reboot ganha raiz nova); `0` desarma. |
| `off` | só na linha de comando: `pristine_roothide.off=1` impede armar durante todo o boot. É a chave de recuperação para um menu de boot. |
| `stats` | contadores (somente leitura). |

O filtro **nunca arma sozinho**: lista vazia, caminho que não existe ou que não é diretório são erro e
deixam o estado anterior como estava.

## Usar sem o resto do Pristine

Este patch não depende de nada do código proprietário.

```sh
# 1. aplicar no kernel (6.18.x)
cd linux-6.18.65
patch -p1 < kernel/roothide/patches/6.18/0001-fs-add-pristine-roothide-root-listing-filter.patch

# 2. configurar:  CONFIG_PRISTINE_ROOTHIDE=y   (em "File systems"; padrão n)

# 3. depois de montar a raiz real, no processo de init:
P=/sys/module/pristine_roothide/parameters
echo 'System/Users/Program Files' > $P/visible
echo 0  > $P/exempt_gid          # ou o gid do grupo que deve ver tudo
echo /  > $P/path
echo 1  > $P/enabled
ls /                              # só as 3 pastas
echo 0  > $P/enabled              # desarma
```

No NixOS, `boot.kernelPatches = [{ name = "pristine-roothide"; patch = ...; structuredExtraConfig =
with lib.kernel; { PRISTINE_ROOTHIDE = yes; }; }];`. O `flake.nix` deste repositório expõe os caminhos
em `lib.roothide.patches` (série do kernel → patch).

## Séries do kernel e como portar

O patch é **por série** (`6.18`). Aplica em 6.18.0 e 6.18.65 (as duas pontas; entre elas
`fs/readdir.c` só ganha 3 linhas). Em 6.12.119 e em 7.3.6 **não** aplica sem ajuste.

Para portar para uma série nova:

1. `git apply --check` no kernel novo. Os pontos de contato são `fs/readdir.c` (as cinco funções de
   preenchimento e os cinco `SYSCALL_DEFINE`/`COMPAT_SYSCALL_DEFINE` que montam o `struct ...callback`),
   `fs/Kconfig` e `fs/Makefile`.
2. Se uma sexta função de preenchimento aparecer em `fs/readdir.c` (ou uma sair), ajuste a lista. Um
   `grep -n "dir_context\|\.actor" fs/readdir.c` mostra todas.
3. Rode os testes abaixo. Os 99 testes cobrem os três jeitos de listar (`readdir` da libc,
   `getdents64` e `getdents` legado), buffers pequenos, `seek`, namespaces, bind mount, chroot,
   grupos e a troca de estado com um leitor concorrente.

## Testes

`tests/ptest.c` é um programa C estático que roda como `/init` de um kernel
[User-Mode Linux](https://docs.kernel.org/virt/uml/user_mode_linux_howto_v2.html) com o patch: 99
verificações (listar com libc, `getdents64`, `getdents` legado, `glob`, `fts`, `scandir`, shell,
`/proc/PID/root`, outro namespace, bind mount, `chroot`; buffers pequenos e `seek`; parâmetros
inválidos; grupo isento por grupo suplementar e por `fsgid`; que o root não é isento; que um usuário
comum não consegue desarmar; 300 trocas de estado com um leitor em paralelo) e, com
`pristine_roothide.off=1`, 5 verificações.

Resultado na última execução: **99 de 99** e **5 de 5**, no UML de 6.18.65.

Para rodar (caminho padrão; precisa de flex, bison, bc e de um `busybox` estático):

```sh
cd linux-6.18.65 && patch -p1 < ../.../0001-fs-add-pristine-roothide-root-listing-filter.patch
make ARCH=um defconfig
scripts/config -e PRISTINE_ROOTHIDE -e BLK_DEV_INITRD -e TMPFS -e DEVTMPFS -e PROC_FS -e SYSFS \
               -e NAMESPACES -d NET -d MODULES
# initramfs: copie tests/initramfs.list.in, troque @PTEST@ e @BUSYBOX@ pelos caminhos
scripts/config --set-str INITRAMFS_SOURCE /caminho/initramfs.list
gcc -static -O2 -o ptest tests/ptest.c
make ARCH=um -j"$(nproc)" linux
./linux mem=256M con0=fd:0,fd:1 con=null ssl=null < /dev/null      # ... SUMMARY pass=99 fail=0
./linux mem=256M con0=fd:0,fd:1 con=null ssl=null pristine_roothide.off=1 < /dev/null
```

> **Nota sobre a verificação.** Onde estes testes foram rodados não havia flex nem bison, então o
> `make defconfig` não existia: a configuração do UML foi gerada com o Kconfiglib em vez disso, e
> o resto (compilação do UML, `ptest`, execução) foi como acima. Os comandos acima são o caminho
> padrão e **não foram executados** lá.

## O que ainda não foi verificado

* Boot em um kernel x86_64 real (não UML): o x86_64 foi **compilado** com `COMPAT` ligado, mas
  não executado. Isso inclui as chamadas `compat` em tempo de execução.
* SMP real: o UML é de uma CPU só; a corrida entre trocar o estado e listar foi exercitada, mas sem
  paralelismo de verdade.
* Sistemas de arquivos além do `ramfs`/`tmpfs` do initramfs: btrfs, ext4, overlayfs na raiz.
* Outras séries do kernel.
