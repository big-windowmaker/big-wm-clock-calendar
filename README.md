<p align="center">
  <img src="data/big-wm-clock-calendar.svg" width="96" alt="Ícone do Relógio e Calendário">
</p>

<h1 align="center">Relógio e Calendário</h1>

<p align="center">
  <b>Hora, data e próximo compromisso num ladrilho do Dock, com um calendário completo a um clique.</b><br>
  Lembretes, calendários locais, assinaturas ICS/WebCal e contas Google, Microsoft, Nextcloud, iCloud e CalDAV.
  Parte do <a href="https://github.com/big-windowmaker">Big WindowMaker</a>.
</p>

<p align="center">
  <a href="https://github.com/big-windowmaker/big-wm-clock-calendar/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/big-windowmaker/big-wm-clock-calendar/actions/workflows/ci.yml/badge.svg"></a>
  <img alt="Versão 0.3.0" src="https://img.shields.io/badge/vers%C3%A3o-0.3.0-4a5a8a">
  <img alt="Licença GPL-2.0-or-later" src="https://img.shields.io/badge/licen%C3%A7a-GPL--2.0--or--later-4a5a8a">
  <img alt="X11 e Wayland" src="https://img.shields.io/badge/sess%C3%B5es-X11%20%C2%B7%20Wayland-4a5a8a">
</p>

<p align="center">
  <img src="docs/screenshots/popup.png" width="100%" alt="Big WindowMaker no X11: o ponteiro parado sobre o ladrilho do Dock (14:19, domingo, 13 de dezembro) abre a agenda com o mês e os compromissos Agora (14:00 a 15:30, Revisão do projeto), Mais tarde hoje (19:30, Jantar com a família; 22:00, Backup semanal) e Amanhã (09:00, Reunião de equipe), e os botões Novo evento e Abrir calendário">
</p>
<p align="center"><sub>O ponteiro parado sobre o ladrilho mostra o mês, o que falta hoje e o que vem amanhã.</sub></p>

## 📑 Sumário

- [O que é](#-o-que-é)
- [Capturas](#-capturas)
- [X11 e Wayland](#-x11-e-wayland)
- [Instalar](#-instalar)
- [Compilar](#-compilar)
- [Usar](#-usar): [o ladrilho](#o-ladrilho), [layouts, estilos e sinais](#layouts-estilos-e-sinais), [o calendário](#o-calendário), [calendários e contas](#calendários-e-contas), [arquivos](#arquivos)
- [Ajuda e problemas](#-ajuda-e-problemas)
- [Contribuir](#-contribuir) · [Créditos](#-créditos) · [Licença](#-licença) · [In English](#-in-english)

## ✨ O que é

O Relógio e Calendário (`big-wm-clock-calendar`) é o relógio do Dock do Big WindowMaker. Ele mostra a
hora, a data e o próximo compromisso num ladrilho de 64 px e abre um calendário completo
(`big-wm-calendar`) quando você precisa de mais.

- Veja a hora, a data e o próximo compromisso sem abrir nada; escolha entre cinco layouts e três estilos.
- Pare o ponteiro sobre o ladrilho para ver o mês e o que falta hoje.
- Receba lembretes pelas notificações da sessão; clicar na notificação abre o calendário naquele dia.
- Organize o dia nas vistas Dia, Semana, Mês, Ano e Agenda; eventos com repetição e lembrete.
- Use calendários locais, assine calendários ICS/WebCal, sincronize contas Google, Nextcloud, iCloud e
  outros servidores CalDAV (RFC 4791) nos dois sentidos e veja os calendários do Outlook.com e do
  Microsoft 365 (somente leitura).
- Senhas, tokens do Google e da Microsoft e endereços completos das assinaturas ficam no chaveiro
  (Secret Service); o `calendars.conf` guarda só o servidor (esquema, host e porta).
- Leve: o ladrilho é um processo pequeno (Xlib e cairo) que acorda uma vez por minuto (por segundo só
  com os segundos piscando) e quando um compromisso começa, termina ou tem lembrete; o calendário, a
  agenda e o menu são outro programa, iniciado pelo D-Bus no primeiro uso.
- Traduzido em 29 idiomas.

![Os cinco layouts do ladrilho (Hora e calendário, Calendário e agenda, Agenda, Completo e Calendário) nos estilos LCD ciano, LED vermelho e monocromático, com o compromisso Reunião às 19:43](docs/screenshots/layouts.png)

## 📸 Capturas

Capturas da versão 0.3.0 no Big WindowMaker (1280×800, sessão X11).

| | |
|---|---|
| ![Calendário na vista Mês de dezembro de 2026: o dia 13 marcado em vermelho, reuniões às segundas, a entrega e o dentista no dia 16, a ceia e o Natal nos dias 24 e 25, e à esquerda o mês pequeno e a lista Calendários com Pessoal e Trabalho](docs/screenshots/calendar.png) | ![Calendário na vista Semana de 13 a 19 de dezembro: a linha vermelha da hora atual sobre a Revisão do projeto no domingo, a Reunião de equipe na segunda, e a Entrega da versão e o Dentista na quarta](docs/screenshots/calendar-week.png) |
| Vista Mês: os compromissos em cada dia | Vista Semana: a linha da hora atual |

<p align="center">
  <img src="docs/screenshots/menu.png" width="80%" alt="Menu do botão direito sobre o ladrilho: Relógio e Calendário, Abrir calendário, Novo evento, Layout, Estilo, Relógio de 24 horas marcado, Piscar os segundos, Discreto (ocultar títulos dos eventos), Opções do Window Maker e Sobre">
</p>
<p align="center"><sub>O botão direito no X11: abrir, novo evento, layout e as opções do ladrilho.</sub></p>

## 💻 X11 e Wayland

O ladrilho é um dock-app do X11: no Wayland ele roda pelo XWayland no Dock do wlmaker, e o calendário
também abre pelo XWayland. No wlmaker, a borda do ladrilho tem também o menu do próprio wlmaker.

| | X11 (Window Maker) | Wayland (wlmaker) |
|---|---|---|
| Ladrilho no Dock, cinco layouts, lembretes | ✅ | ✅ (pelo XWayland) |
| Clique esquerdo, roda e botão do meio | ✅ | ✅ |
| Menu do botão direito | o do próprio programa, com *Opções do Window Maker…* e *Sobre* | o do próprio programa, sem *Opções do Window Maker…*; na borda do ladrilho, o do wlmaker (`/usr/share/wlmaker/Dockapps.d/big-wm-clock-calendar.plist`): abrir, novo evento, layout, estilo, 24 horas, piscar os segundos e discreto |
| Onde o menu guarda as opções | `~/.config/big-wm/clock-calendar.conf` | `~/.config/wlmaker/big-wm-clock-calendar.plist`, copiado para o mesmo `clock-calendar.conf` |
| Calendário (`big-wm-calendar`) | ✅ | ✅ (pelo XWayland) |

## 📥 Instalar

**No Big WindowMaker ele já vem instalado** pela ISO e fica no Dock das duas sessões, no lugar do
`wmclock`.

Em outro Manjaro ou BigLinux, ative o repositório assinado `[big-wm]` (o passo a passo completo está no
[README do repositório](https://github.com/big-windowmaker/repo#ativar)):

```sh
curl -fsSLO https://raw.githubusercontent.com/big-windowmaker/repo/main/keys/big-wm.asc
gpg --show-keys big-wm.asc      # 2F36 D64F 633B BA80 052F  4893 4AF5 FC29 61C2 E4AF
sudo pacman-key --add big-wm.asc
sudo pacman-key --lsign-key 2F36D64F633BBA80052F48934AF5FC2961C2E4AF
```

Em `/etc/pacman.conf`, **antes** do primeiro repositório (`[core]`, ou `[biglinux-priority]` no
BigLinux):

```ini
[big-wm]
SigLevel = Required
Server = https://github.com/big-windowmaker/repo/releases/download/$arch
```

Depois:

```sh
sudo pacman -Syu big-wm-keyring
sudo pacman -S big-wm-clock-calendar
```

| Pacote | Para quê |
|---|---|
| `libx11`, `libxext`, `cairo`, `pango`, `ttf-dejavu` | o ladrilho |
| `gtk3` | o calendário, a agenda e o menu |
| `glib2`, `libical` (4 ou mais) | eventos e repetições (iCalendar, RFC 5545) |
| `libsoup3` | assinaturas e contas CalDAV (traz o `glib-networking`, para o https) |
| `libsecret` | senhas, tokens e endereços no chaveiro |
| `json-glib` | o login das contas Google e Microsoft e os eventos do Microsoft Graph |
| `glibc`, `hicolor-icon-theme` | base e ícone |
| `gnome-keyring` (opcional) | o chaveiro, ou outro Secret Service |
| `big-wm-session` (opcional) | a sessão do Big WindowMaker, com o ladrilho no Dock |
| `wlmaker` (opcional) | o menu do botão direito no wlmaker |

Remover, fora do Big WindowMaker: `sudo pacman -R big-wm-clock-calendar` (no Big WindowMaker o
`big-wm-session` depende dele; veja [Ajuda](#-ajuda-e-problemas) para voltar ao `wmclock`). Os calendários ficam em `~/.local/share/big-wm-clock-calendar/`
(veja [Arquivos](#arquivos)).

## 🔧 Compilar

Para compilar: `meson`, `gcc`, `pkgconf`, `gettext` e as bibliotecas de [Instalar](#-instalar).

```sh
git clone https://github.com/big-windowmaker/big-wm-clock-calendar.git
cd big-wm-clock-calendar
meson setup build --prefix=/usr
meson compile -C build      # build/big-wm-clock-calendar, build/big-wm-calendar e build/big-wm-calendar-sync
meson test -C build
sudo meson install -C build
```

| Teste | O que cobre |
|---|---|
| `face` | os layouts, estilos e sinais do ladrilho |
| `store`, `agenda`, `calendars`, `rule` | arquivos `.ics`, a agenda do dia, a lista de calendários e as repetições |
| `settings`, `sun` | as opções do ladrilho e o nascer e o pôr do sol |
| `dav`, `secret` | as respostas do CalDAV e o chaveiro |
| `sync` | a sincronização e o login do Google e da Microsoft contra um servidor de teste em Python, com um chaveiro num barramento próprio |
| `desktop` | o `.desktop` (`desktop-file-validate`) |

Para o teste `sync`: `python`, `python-gobject`, `dbus` e `gnome-keyring`; para o `desktop`,
`desktop-file-utils` (sem ele, o teste não entra).

**Pacote do Arch/Manjaro.** O [PKGBUILD](pkgbuild/PKGBUILD) compila a tag da versão;
`CLOCK_CALENDAR_SOURCE` troca a fonte, por exemplo para a cópia local (o makepkg leva só o que já foi
**commitado**):

```sh
cd pkgbuild
CLOCK_CALENDAR_SOURCE="git+file://$PWD/.." makepkg -si
```

## 🚀 Usar

No Big WindowMaker o ladrilho já está no Dock. Em outra sessão Window Maker, rode `big-wm-clock-calendar`,
arraste o ícone para o Dock e marque-o para iniciar com a sessão. Um segundo `big-wm-clock-calendar` na
mesma sessão sai sem abrir outro ladrilho.

### O ladrilho

| No ladrilho | Faz |
|---|---|
| Clique esquerdo, roda do mouse | troca o layout (o escolhido é lembrado) |
| Arrastar com o botão esquerdo | move o ladrilho, como nos outros dock-apps |
| Botão do meio | abre o calendário |
| Botão direito | o menu: *Abrir calendário*, *Novo evento…*, *Layout*, *Estilo*, *Relógio de 24 horas*, *Piscar os segundos*, *Discreto (ocultar títulos dos eventos)*, *Opções do Window Maker…* (só no Window Maker) e *Sobre* |
| Ponteiro parado (0,6 s) | a agenda: o mês, *Agora*, *Mais tarde hoje* (ou *Nada mais hoje*), *Amanhã* quando há compromissos, *Novo evento* e *Abrir calendário*; depois de um clique nela, Esc, o botão de fechar, um clique fora ou o ponteiro longe dela por 10 segundos a fecham (no Wayland, ela fecha quando o ponteiro sai) |

Os layouts, na ordem do clique: *Calendário*, *Hora e calendário* (o padrão), *Calendário e agenda*,
*Agenda* e *Completo*. O padrão do relógio de 24 horas vem do idioma. *Discreto* esconde os títulos dos
compromissos no ladrilho, para quem compartilha a tela; a agenda do ponteiro parado e os lembretes
continuam mostrando os títulos.

### Layouts, estilos e sinais

| Layout | Mostra |
|---|---|
| Calendário | folha de calendário com dia da semana, dia grande, mês e ano |
| Hora e calendário | relógio e folha de calendário com dia da semana, dia e mês, como no wmclock |
| Calendário e agenda | data, hora do próximo compromisso de hoje, quantos vêm depois e o total do dia |
| Agenda | o próximo compromisso (hoje ou até um ano adiante): data, hora, título e quanto falta, em dias, horas e minutos (os minutos saem quando não cabem legíveis) |
| Completo | relógio e folha com a data e a hora do próximo compromisso de hoje |

Os estilos (*Estilo* no menu) são LCD ciano (o padrão), LED vermelho e monocromático; o LCD, os dígitos e
a folha vêm do wmclock, e entre as peças aparece o próprio ladrilho do Dock. *Piscar os segundos* faz os
dois-pontos piscarem a cada segundo. Nos layouts com relógio, um sinal à esquerda dos dígitos diz, nesta
ordem de prioridade:

![Os sinais do relógio: normal, dois-pontos apagado na piscada, sino, ponto de compromisso, lua, nascer e pôr do sol](docs/screenshots/states.png)

| Sinal | Quando |
|---|---|
| Sino | um lembrete já tocou e o compromisso ainda não começou |
| Ponto | um compromisso com hora está acontecendo |
| Sol subindo, sol descendo | da meia hora antes à meia hora depois do nascer e do pôr do sol |
| Lua | à noite; os dígitos também escurecem |

Nascer e pôr do sol vêm da cidade do fuso horário do sistema (a tabela de fusos do tzdata), sem rede e
sem configuração: longe dessa cidade, os horários podem errar em alguns minutos. Num fuso sem cidade,
como UTC, não aparecem sol, lua nem escurecimento.

Os lembretes chegam pelas notificações da sessão; clicar na notificação abre o calendário no dia do
compromisso. O ladrilho guarda os lembretes já mostrados, e reiniciar a sessão não os repete.

### O calendário

`big-wm-calendar` (no menu de aplicativos, **Calendário**) abre o calendário; `big-wm-calendar
--new-event` abre direto o editor de um evento novo.

| Tecla | Faz |
|---|---|
| Ctrl+1 a Ctrl+5 | vistas Dia, Semana, Mês, Ano e Agenda |
| Page Up, Page Down (ou Alt+setas) | período anterior e seguinte |
| Ctrl+T ou Home | hoje |
| Ctrl+N | novo evento |
| Ctrl+O | importar eventos (arquivo iCalendar) |
| Ctrl+W | fechar a janela |
| Ctrl+Q | sair |

O menu da janela (☰) tem *Importar eventos…*, *Exportar um calendário…* e *Calendários e contas…*.
Um evento tem título, calendário, dia inteiro ou horário, local, link, notas, lembrete (no início, 5, 10,
15 ou 30 minutos, 1 hora ou 1 dia antes) e repetição: todos os dias, todo dia útil (segunda a sexta),
toda semana, todo mês ou todo ano, para sempre, até uma data ou um número de vezes. Ao mudar ou excluir
um evento que se repete, você escolhe entre só aquele dia e todas as repetições.

### Calendários e contas

No menu do calendário, **Calendários e contas…**:

- **Novo calendário**: fica só neste computador.
- **Assinar…**: um endereço `https://`, `http://`, `webcal://` ou `webcals://`; somente leitura, baixado de
  novo a cada hora (de 5 minutos a uma semana, chave `Refresh` em `calendars.conf`, em minutos). Os endereços
  `webcal://` e `webcals://` são baixados por https: um calendário que só existe em http usa o `http://`.
  Um calendário do Outlook.com ou do Microsoft 365 também entra assim, sem login, pelo link ICS que o
  Outlook publica ([docs/contas.md](docs/contas.md#sem-login-o-link-ics)).
- **Adicionar conta**: **Google…** (o login abre no navegador; o pacote precisa ter sido compilado com um
  cliente OAuth, veja [docs/google-oauth.md](docs/google-oauth.md)), **Microsoft…** (Outlook.com e
  Microsoft 365, somente leitura: o login abre no navegador e o pacote precisa do app do Entra, veja
  [docs/microsoft-oauth.md](docs/microsoft-oauth.md)), **Nextcloud…**, **iCloud…** (com uma
  senha específica de app, nunca a senha da Conta Apple) ou **Outro servidor CalDAV…**; o programa procura
  os calendários da conta e você escolhe quais adicionar. Mudanças feitas aqui e no servidor vão para os
  dois lados. A senha só segue por https (ou para o próprio computador). Passo a passo de cada conta em
  [docs/contas.md](docs/contas.md).
- **Sincronizar agora** (o botão de atualizar): roda a sincronização na hora e relê a lista inteira de
  eventos de cada conta; as rodadas automáticas só a releem quando o servidor diz que o calendário mudou, e
  ao menos uma vez por dia.

Quando o mesmo evento muda aqui e no servidor, vale a versão do servidor e a sua fica guardada em
`~/.local/state/big-wm-clock-calendar/conflicts/`; a linha da conta mostra **Revisar alterações…**, que põe
cada uma ao lado da versão atual para você manter a do servidor ou usar a sua, que volta ao servidor na
sincronização seguinte. Excluir um calendário manda o arquivo dele e as alterações guardadas para a lixeira
(de uma conta, só a cópia deste computador; o servidor mantém os eventos).

A sincronização roda pelo ladrilho (um minuto depois de entrar na sessão, depois a cada menor intervalo
entre as assinaturas e contas, baixando as que já passaram do seu, ao voltar da suspensão, quando a rede
volta e de novo em 5, 15 e 60 minutos depois de uma falha) e ao abrir o calendário. À mão:

```sh
big-wm-calendar-sync                  # todos os calendários remotos
big-wm-calendar-sync --due            # só os que já passaram do intervalo
big-wm-calendar-sync --discover=https://cloud.example.com --user=NOME   # lista os calendários; senha na entrada padrão
```

A senha digitada direto no terminal aparece na tela; para não mostrá-la:

```sh
read -rs SENHA && printf '%s\n' "$SENHA" | big-wm-calendar-sync --discover=https://cloud.example.com --user=NOME; unset SENHA
```

### Arquivos

| Caminho | Guarda |
|---|---|
| `~/.config/big-wm/clock-calendar.conf` | layout e opções do ladrilho (`Layout`, `Style`, `Hours24`, `Seconds`, `Discreet`, `HoverDelay` em ms, de 0 a 5000; 0 desliga a agenda ao parar o ponteiro) |
| `~/.config/big-wm/calendars.conf` | nome, cor, tipo e servidor de cada calendário |
| `~/.local/share/big-wm-clock-calendar/calendars/` | um arquivo `.ics` por calendário |
| `~/.local/state/big-wm-clock-calendar/sync/` | estado da sincronização |
| `~/.local/state/big-wm-clock-calendar/conflicts/` | as suas versões de eventos que mudaram também no servidor |
| `~/.local/state/big-wm-clock-calendar/reminded` | os lembretes já mostrados |

## 🆘 Ajuda e problemas

- **A agenda não aparece ao parar o ponteiro:** veja `HoverDelay` em `clock-calendar.conf` (0 desliga).
- **Os lembretes não aparecem:** precisam de um servidor de notificações na sessão (o Big WindowMaker já
  tem um).
- **A conta CalDAV não salva a senha:** precisa de um chaveiro (Secret Service), como o `gnome-keyring`.
- **Um evento mudou sozinho depois de sincronizar:** foi mudado também no servidor; em *Calendários e
  contas…*, **Revisar alterações…** na linha da conta mostra a sua versão ao lado da atual.
- **A conta Google ou Microsoft pede para entrar de novo:** o acesso foi retirado na conta ou expirou; entre
  de novo em **Adicionar conta › Google…** (ou **Microsoft…**) com a mesma conta
  ([docs/contas.md](docs/contas.md)).
- **Quero o `wmclock` de volta no Big WindowMaker:** `/usr/lib/big-wm/big-wm-dock-clock --undo` (vale no
  próximo login).

Ainda com problema? Abra uma [issue](https://github.com/big-windowmaker/big-wm-clock-calendar/issues) com a
sessão (X11 ou Wayland) e, se puder, uma captura.

## 🤝 Contribuir

- Código: um *pull request* ao `main` com `meson test -C build` passando; o CI compila, testa e empacota.
  Leia o [guia de contribuição](https://github.com/big-windowmaker/.github/blob/main/CONTRIBUTING.md).
- Tradução: os catálogos ficam em `po/` (29 idiomas em `po/LINGUAS`); `meson compile -C build
  big-wm-clock-calendar-pot` regenera o `.pot` e `meson compile -C build big-wm-clock-calendar-update-po`
  atualiza os `.po`.
- Mudanças de cada versão: [CHANGELOG](CHANGELOG.md).

## 🙏 Créditos

**Mantenedores do Big WindowMaker:** Rafael Ruscher <rruscher@gmail.com> e
Barnabé Di Kartola <barnabedikartola@gmail.com>.

**Agradecimentos especiais:** Alfredo Kojima (pelo [Window Maker](https://www.windowmaker.org/)),
Philipp Kaeser (pelo [wlmaker](https://github.com/phkaeser/wlmaker)), Bruno Gonçalves (pelo
[BigLinux](https://www.biglinux.com.br/)) e Tales A. Mendonça (pela [BigCommunity](https://communitybig.org)).

Os dígitos do LCD e da folha de calendário vêm do wmclock, Copyright (C) 1999 Jim Knoble,
GPL-2.0-or-later.

## 📄 Licença

GPL-2.0-or-later. Veja [LICENSE](LICENSE).

## 🌐 In English

**Clock & Calendar** (`big-wm-clock-calendar`) is the Big WindowMaker Dock clock: a 64 px tile with the
time, the date and the next event in five layouts and three styles, an agenda when the pointer rests on
it, reminders through the session's notifications, and a full calendar (`big-wm-calendar`) with Day,
Week, Month, Year and Agenda views, recurring events, iCalendar import and export, local calendars,
ICS/WebCal subscriptions, two-way sync with Google, Nextcloud, iCloud and other CalDAV accounts, and
read-only Outlook.com and Microsoft 365 calendars through Microsoft Graph. Passwords, Google and
Microsoft tokens and subscription addresses stay in the keyring. It runs on X11 and, through
XWayland, in the wlmaker Dock.

- **Install:** it ships with the Big WindowMaker ISO. On another Manjaro or BigLinux, enable the signed
  [`[big-wm]` repository](https://github.com/big-windowmaker/repo#ativar), then run
  `sudo pacman -S big-wm-clock-calendar`.
- **Build:** `meson setup build --prefix=/usr && meson compile -C build && meson test -C build`; the
  PKGBUILD is in [`pkgbuild/`](pkgbuild/PKGBUILD).
- **Use:** left click or the wheel changes the layout, the middle button opens the calendar, the right
  button opens the menu; in the calendar, Ctrl+1 to Ctrl+5 switch views and Ctrl+N creates an event.

Maintainers: Rafael Ruscher and Barnabé Di Kartola. License: GPL-2.0-or-later.
