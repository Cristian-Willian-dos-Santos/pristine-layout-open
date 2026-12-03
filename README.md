# Pristine Layout (livre)

Usado para a arquitetura de diretórios da plataforma Pristine.

Este repositório tem a parte **livre** do layout do Pristine: a raiz do sistema de arquivos que lista só
`System`, `Users` e `Program Files`. O código proprietário (os módulos NixOS que montam a hierarquia, os
grupos, o `sudo` e os testes de sistema) fica no repositório privado `pristine-layout-core`, que depende
deste. **Este repositório não depende de nada proprietário** e funciona sozinho.

## O que há aqui

| Caminho | O que é | Licença |
| --- | --- | --- |
| `kernel/roothide/patches/` | o patch do kernel Linux (por série: `6.18`) | GPL-2.0 |
| `kernel/roothide/tests/` | o teste do patch (`ptest.c`) e o modelo do initramfs | GPL-2.0 (`ptest.c`) |
| `kernel/roothide/README.md` | desenho, interface, como usar sem o Pristine, como portar, testes | GPL-3.0 |
| `flake.nix` | expõe `lib.roothide.patches` (série do kernel → patch), sem depender de nada | GPL-3.0 |
| `LICENSE` | GPLv3, do repositório | |
| `LICENSES/GPL-2.0.txt` | texto da GPLv2 que acompanha os arquivos que são parte do kernel | |

### Por que duas licenças

O patch é uma obra derivada do kernel Linux, que é **GPL-2.0 apenas** (não "ou posterior"). Código
GPLv3 não pode entrar nele. Por isso o patch e o teste dele levam `SPDX-License-Identifier: GPL-2.0`,
como o kernel; o resto do repositório segue a GPLv3 do `LICENSE`. Os dois lados ficam em arquivos
separados, sem se misturar.

## A ideia

A raiz do Pristine mostra três pastas, inspirada no Windows (`Program Files`) e no macOS (`System`,
`Users`):

```
/
├── System         o sistema: Current, Configuration, Boot, Logs, Store
├── Users          os homes dos usuários (o /home é um link para cá)
└── Program Files  os programas; em cada home, ~/Program Files guarda Config, Data, Cache e State
```

Só que um NixOS precisa de muitos outros nomes na raiz (`/nix`, `/etc`, `/run`, `/bin/sh`...), gravados em
caminhos absolutos dentro dos binários. Eles continuam lá. O que o patch muda é **só o que a listagem da
raiz informa**: `ls /`, `find /`, o shell, o Dolphin, qualquer emulador de terminal e o console de texto
mostram as três pastas, porque todos terminam na mesma função do kernel. Não é controle de acesso: o
caminho digitado continua abrindo. Veja [`kernel/roothide/README.md`](kernel/roothide/README.md).

## Estado do projeto

> Este bloco é o mesmo no `pristine-layout-open` e no `pristine-layout-core`. Atualizado em 2026-12-02.

### Implementado

* **Hierarquia de pastas** (módulo `pristine-layout`, no `-core`): `/System`, `/Users`, `/Program Files`,
  homes em `/Users`, XDG (`Config`, `Data`, `Cache`, `State`) em `~/Program Files`, migração segura,
  auditor da raiz. Avaliado contra o nixpkgs 26.05 e exercitado com uma raiz de mentira.
* **Filtro da raiz no kernel** (este repositório + módulo `pristine-roothide`, no `-core`):
  * patch para o kernel 6.18 (aplica em 6.18.0 e 6.18.65), compilado também para x86_64 com `COMPAT`;
  * teste de baixo nível em UML: **99 de 99** (e 5 de 5 com `pristine_roothide.off=1`);
  * teste de ponta a ponta dos scripts gerados pelo NixOS contra esse kernel, com `sudo` real:
    **84 de 84** (e 8 de 8 com `off=1`). Esse teste já pegou um defeito real, corrigido.

### Em andamento

* **Verificação em sistema real**: boot em VM NixOS (systemd, login no TTY, Dolphin, Flatpak, Steam),
  SMP de verdade, btrfs. Nada disso foi executado ainda.

### Próximas etapas (sem datas)

1. **Verificação em sistema real** (acima) e teste de VM do NixOS rodando em CI.
2. **Cache binário do kernel do Pristine.** Um kernel com patch não está no `cache.nixos.org`: sem
   cache, a primeira instalação e cada atualização de kernel compilam o kernel na máquina do usuário.
3. **Nomes traduzidos no gerenciador de arquivos.** Hoje as traduções ficam nos `.directory`
   (`Name[pt_BR]=`), mas o Dolphin deve mostrar o nome real. A solução é um patch no `kio_file` (nome de
   exibição a partir do `.directory`).
4. **Novas séries do kernel** (6.19, 7.x) e um teste automático que aplique o patch a cada versão
   estável nova.
