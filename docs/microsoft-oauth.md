# App do Microsoft Entra (para quem compila o pacote)

As contas Outlook.com e Microsoft 365 entram pelo OAuth 2.0 de apps
instalados, como as do Google: o login acontece no navegador, o programa
recebe a resposta em `http://localhost:<porta>` e troca o código por tokens
com PKCE. Os eventos vêm do Microsoft Graph e ficam **somente leitura** neste
computador. Para isso, o pacote leva o ID de um app registrado no Microsoft
Entra. Sem ele, **Adicionar conta** não oferece Microsoft; as outras contas
funcionam do mesmo jeito.

## Registrar o app

A Microsoft só registra apps dentro de um locatário (tenant) do Entra. Uma
conta gratuita do Azure cria um, o **Default Directory**. Os nomes abaixo são
os do portal em inglês.

No [Microsoft Entra admin center](https://entra.microsoft.com):

1. **Entra ID › App registrations › New registration**.
2. **Name**: o nome que aparece na página de consentimento (por exemplo,
   "Relógio e Calendário do Big WindowMaker").
3. **Supported account types**: **Any Entra ID Tenant + Personal Microsoft
   accounts**, para aceitar contas pessoais e de trabalho ou escola.
4. **Register**. Na página **Overview**, anote o **Application (client) ID**.
5. **Authentication**: adicione a plataforma **Mobile and desktop
   applications** com o URI de redirecionamento `http://localhost`. A
   Microsoft ignora a porta de `localhost`, então o programa usa uma porta
   livre a cada login.
6. **API permissions › Add a permission › Microsoft Graph › Delegated
   permissions**: `Calendars.Read`, `offline_access`, `openid` e `profile`. O
   `User.Read` que o registro traz não é usado e pode ser removido.

O app é um cliente público: não crie chave secreta nem certificado.

## Contas de trabalho e escola

Uma organização pode exigir que o administrador aprove apps de terceiros, ou
aceitar só apps de editores verificados. Nesses casos, a página de login
avisa que precisa de aprovação e o login para ali. A verificação de editor
(**Branding & properties › Publisher verification**) exige uma conta do
Microsoft AI Cloud Partner Program da organização que publica o pacote.
Contas pessoais (Outlook.com, Hotmail) não passam por isso.

## Compilar com o app

O ID entra na compilação, nunca no repositório:

```sh
cd pkgbuild
MICROSOFT_CLIENT_ID="00000000-0000-0000-0000-000000000000" \
CLOCK_CALENDAR_SOURCE="git+file://$PWD/.." makepkg -si
```

Com meson direto: `meson setup build -Dmicrosoft_client_id=...`.

## Conferir

Depois de instalar, **Calendários e contas… › Adicionar conta ›
Microsoft…**, **Entrar com a Microsoft** e uma conta de teste. Os calendários
dela aparecem para escolher. Cada sincronização baixa de novo os eventos de
um ano para trás até dois anos à frente.
