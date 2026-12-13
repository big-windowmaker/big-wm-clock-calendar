# Cliente OAuth do Google (para quem compila o pacote)

As contas Google entram pelo OAuth 2.0 de apps instalados: o login acontece
no navegador, o programa recebe a resposta em `http://127.0.0.1:<porta>` e
troca o código por tokens com PKCE. Para isso, o pacote leva o ID de um
cliente OAuth de um projeto do Google Cloud. Sem ele, **Adicionar conta** não
oferece Google; as outras contas funcionam do mesmo jeito.

## Registrar o cliente

No [Google Cloud Console](https://console.cloud.google.com/):

1. Crie um projeto (ou use um existente) para o programa.
2. Em **APIs e serviços › Biblioteca**, ative a **CalDAV API**.
3. Em **Google Auth Platform**:
   - **Branding**: o nome que aparece na página de consentimento (por
     exemplo, "Relógio e Calendário do Big WindowMaker") e um e-mail de
     suporte.
   - **Público-alvo**: tipo **Externo**.
   - **Acesso a dados**: os escopos `openid`, `.../auth/userinfo.email` e
     `https://www.googleapis.com/auth/calendar`. O CalDAV do Google só aceita
     esse último, que dá leitura e escrita nos calendários.
   - **Clientes › Criar cliente**, tipo **App para computador** (Desktop app).
     Anote o **ID do cliente** e a **chave secreta do cliente**.

O endereço de retorno não precisa ser cadastrado: um cliente de app para
computador aceita `http://127.0.0.1` em qualquer porta.

## Teste e publicação

Enquanto o app está em **Teste**, só entram as contas listadas em
**Público-alvo › Usuários de teste** (até 100), e o Google invalida o acesso
depois de 7 dias: a linha do calendário passa a pedir um novo login. Para
uso geral, publique o app; como o escopo de calendário é sensível, o Google
pede a verificação do app, e até ela sair a página de consentimento avisa que
o app não foi verificado.

## Compilar com o cliente

O ID e a chave entram na compilação, nunca no repositório:

```sh
cd pkgbuild
GOOGLE_CLIENT_ID="123-abc.apps.googleusercontent.com" \
GOOGLE_CLIENT_SECRET="GOCSPX-..." \
CLOCK_CALENDAR_SOURCE="git+file://$PWD/.." makepkg -si
```

Com meson direto: `meson setup build -Dgoogle_client_id=... -Dgoogle_client_secret=...`.

O Google trata a chave de um app para computador como pública (qualquer
cópia do programa a contém); a segurança do login vem do PKCE e do retorno
só para este computador. Mesmo assim, ela fica fora do Git, como os outros
dados de registro.

## Conferir

Depois de instalar, **Calendários e contas… › Adicionar conta › Google…**,
**Entrar com o Google** e uma conta de teste. Os calendários dela aparecem
para escolher; a sincronização usa o mesmo motor das contas CalDAV.
