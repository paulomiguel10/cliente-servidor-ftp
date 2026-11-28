# Projeto RC 2026/S2 — Cliente-Servidor FTP (Windows, C)

Cliente e servidor FTP com protocolo próprio, canal de controle na porta **20001/TCP** e canal de dados em **modo ativo** (o servidor conecta no cliente a partir da porta **20000/TCP**).

Usa **Winsock2** (sockets do Windows) e **threads da API do Windows** (`CreateThread`, `CRITICAL_SECTION`). Compila no **GCC/MinGW** e no **Visual Studio**.

## Arquivos

| Arquivo | O que tem |
|---|---|
| `protocolo.h` | Portas, limites, códigos de comando/resposta e a struct `Pacote` (seq, cmd, len, payload) |
| `protocolo.c` | `iniciar_winsock()`, `enviar_pacote()`, `enviar_texto()`, `receber_pacote()`, usados pelos dois lados |
| `servidor.c` | Thread por cliente, tabela de controle, limite de 10 sessões e todos os comandos |
| `cliente.c` | Thread de comandos + thread de dados, prompt `maquina:/dir/>` |
| `compilar.bat` | Compila tudo com o GCC |
| `arquivos_servidor/` | Pasta de exemplo para o servidor servir |

## Comandos

| Comando | O que faz | Canal usado |
|---|---|---|
| `ls` | Lista os arquivos da pasta do servidor | dados |
| `get <arq>` | Baixa um arquivo do servidor para a pasta do cliente | dados (servidor → cliente) |
| `put <arq>` | Envia um arquivo da pasta do cliente para o servidor | dados (cliente → servidor) |
| `delete <arq>` | Apaga um arquivo no servidor | controle |
| `bin` | Modo BINARY: copia os bytes exatos (padrão) | controle |
| `ascii` | Modo ASCII: arquivo de texto, com conversão de fim de linha | controle |
| `echo <texto>` | Teste: o servidor devolve o texto pelo canal de dados | dados |
| `quit` | Encerra a sessão | controle |

## Compilar

**GCC (MinGW-w64)**, na pasta do projeto:

```bat
compilar.bat
```

**Visual Studio**, no "Developer Command Prompt for VS":

```bat
cl /utf-8 /W3 servidor.c protocolo.c
cl /utf-8 /W3 cliente.c protocolo.c
```

## Rodar

> **Importante:** o servidor e o cliente precisam usar **pastas diferentes**. O `get` grava o arquivo na pasta do cliente. Se as pastas forem a mesma, o cliente sobrescreve o arquivo que o servidor está lendo.

Terminal 1 (servidor, servindo a pasta de exemplo):

```bat
servidor.exe arquivos_servidor
```

Terminal 2 (cliente, na pasta do projeto):

```bat
cliente.exe 127.0.0.1 joao
```

Exemplo de sessão:

```
[OK] Conexão estabelecida com sucesso
[OK] Porta de dados registrada
PC01:C:/.../arquivos_servidor/> ls
  teste.txt                                          89 bytes
[OK] LS: 1 itens
PC01:C:/.../arquivos_servidor/> get teste.txt
[dados] 89 bytes gravados em teste.txt
[OK] GET teste.txt: 89 bytes enviados (BIN)
PC01:C:/.../arquivos_servidor/> put README.md
[dados] 5321 bytes enviados de README.md
[OK] PUT README.md: 5321 bytes recebidos (BIN)
PC01:C:/.../arquivos_servidor/> delete README.md
[OK] Arquivo README.md apagado
PC01:C:/.../arquivos_servidor/> quit
[OK] Até logo!
```

**Firewall:** na primeira execução, o Windows pergunta se pode liberar o servidor **e o cliente**. Clique em **Permitir acesso**. O cliente também precisa ser liberado porque, no modo ativo, é o servidor que conecta nele. Para testar entre dois PCs, use o IP do servidor (descubra com `ipconfig`) e deixe as duas máquinas na mesma rede.

## Protocolo

Todo pacote tem um cabeçalho de 9 bytes, seguido do payload:

| Campo | Tamanho | Descrição |
|---|---|---|
| `seq` | 4 bytes | Número de sequência (ordem de rede) |
| `cmd` | 1 byte | Código do comando ou da resposta |
| `len` | 4 bytes | Tamanho do payload (ordem de rede), até 4096 |
| `payload` | `len` bytes | Texto, nome de arquivo ou pedaço do arquivo |

**Códigos:** LOGIN=1, PORTA=2, QUIT=3, GET=4, PUT=5, BIN=6, ASCII=7, LS=8, DELETE=9, ECHO=10. Respostas: OK=100, ERRO=101, DADOS=102, FIM=103.

### Fluxo de uma sessão

1. O cliente conecta na porta 20001. O servidor responde `OK "Conexão estabelecida com sucesso"` ou `ERRO "Número de usuários excedido"`.
2. `LOGIN <usuario>`: o servidor guarda o usuário e o endereço socket na tabela de controle e responde `maquina:/dir/`, que o cliente usa no prompt.
3. `PORTA <porta>`: o cliente informa em que porta a thread de dados dele está escutando.
4. A cada comando, o servidor confere se o endereço socket de origem é o mesmo do login.

### Fluxo de uma transferência (ex.: GET)

```
Cliente (controle)          Servidor                     Cliente (thread de dados)
  GET arquivo  ---------->  abre o arquivo
                            cria a thread de dados
                            bind(20000) + connect  ----> accept()
                            DADOS seq=0 ...        ----> grava
                            DADOS seq=1 ...        ----> grava
                            FIM                    ----> fecha a conexão
                            (espera o cliente fechar)
  <-------------------  OK "GET arquivo: N bytes"
```

- No **PUT** é o contrário: o servidor conecta, mas quem envia DADOS e FIM é o cliente.
- Quem recebe confere se o `seq` vem em ordem (0, 1, 2...). Se não vier, a transferência é cancelada.
- No PUT, o servidor grava primeiro em `arquivo.part` e só renomeia no fim, para não destruir o arquivo antigo se a transferência falhar.

## Problemas encontrados e soluções (base para o documento)

| Problema | Solução |
|---|---|
| O TCP é um fluxo contínuo de bytes, sem divisão entre mensagens. Quem recebe não sabe onde um pacote termina | Campo `len` no cabeçalho, e laços `enviar_tudo`/`receber_tudo` que repetem `send`/`recv` até completar |
| Vários clientes usam a porta 20000 do servidor ao mesmo tempo | `SO_REUSEADDR` no socket de dados. Cada conexão é única porque o destino (IP:porta do cliente) muda |
| Depois de fechar, uma conexão fica em `TIME_WAIT` (até 4 min no Windows), e quem fecha primeiro não consegue reabrir a mesma conexão | O **cliente fecha primeiro** o canal de dados. O servidor espera o fechamento e só então fecha o dele |
| No modo ativo, o cliente precisa aceitar conexões de entrada | O cliente abre uma porta livre (`bind` na porta 0) e informa ao servidor com `PORTA`. Também é preciso liberar o firewall |
| Vários clientes alterando a tabela de controle ao mesmo tempo | Acesso protegido por `CRITICAL_SECTION` |
| Um cliente poderia pedir `..\..\Windows\arquivo` e sair da pasta servida | `nome_valido()` recusa `..`, `\`, `/`, `:` e outros caracteres especiais |
| No modo texto, o Windows trata o byte `0x1A` como fim de arquivo e converte `\r\n` | Arquivos binários usam `"rb"`/`"wb"` (modo BIN). O modo ASCII usa `"r"`/`"w"` de propósito |
| Uma falha no meio do PUT apagaria o arquivo antigo | Grava em `.part` e renomeia só no fim |
| Acentos aparecem errados no console do Windows | `SetConsoleOutputCP(CP_UTF8)` |

## Diferenças Windows x Linux
- É preciso chamar `WSAStartup()` antes de usar qualquer socket, e `WSACleanup()` no fim.
- O socket é do tipo `SOCKET`, e não `int`. Fecha com `closesocket()`, não com `close()`.
- Erros vêm de `WSAGetLastError()`, não de `errno`.
- Threads: `CreateThread` e `WaitForSingleObject` no lugar de `pthread_create` e `pthread_join`. O mutex é a `CRITICAL_SECTION`.
- O `SO_RCVTIMEO` recebe um `DWORD` em milissegundos.
- Para listar arquivos, usa-se `FindFirstFileA`/`FindNextFileA` no lugar de `opendir`/`readdir`.

## Testes para fazer antes da entrega

- [ ] `ls`, `get`, `put` e `delete` com um `.txt` e com um arquivo binário (uma imagem ou um PDF)
- [ ] Conferir se o arquivo chegou igual: `certutil -hashfile arquivo MD5` nas duas pastas
- [ ] 3 clientes ao mesmo tempo (3 terminais)
- [ ] 11º cliente recusado com "Número de usuários excedido"
- [ ] Erros: `get` de arquivo que não existe, `get ..\arquivo`, `put` de arquivo local que não existe
- [ ] (Se der) servidor num PC e cliente em outro

## Referências
- Microsoft — Getting Started with Winsock: https://learn.microsoft.com/windows/win32/winsock/getting-started-with-winsock
- Microsoft — documentação de `CreateThread`, `CRITICAL_SECTION`, `FindFirstFileA`
- Beej's Guide to Network Programming: https://beej.us/guide/bgnet/
- RFC 959 — File Transfer Protocol (FTP), seção sobre modo ativo/PORT
- KUROSE, J.; ROSS, K. *Redes de Computadores e a Internet: uma abordagem top-down*. Pearson. (capítulo 2, FTP e programação de sockets)
