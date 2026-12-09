# Projeto RC 2026/S2 — Cliente/Servidor FTP

João Vitor e Paulo Miguel · Redes de Computadores · UEA/EST

Cliente e servidor FTP em C para Windows (Winsock2 + threads Win32), com protocolo próprio sobre TCP.

- Controle: TCP **20001** (servidor escuta)
- Dados: TCP **20000**, modo ativo (servidor conecta na porta informada pelo cliente)
- Até 10 sessões simultâneas

## Arquivos

| Arquivo | Conteúdo |
|---|---|
| `protocolo.h/.c` | Formato do pacote, códigos e envio/recebimento |
| `servidor.c` | Servidor: tabela de controle, threads de sessão e de transferência |
| `cliente.c` | Cliente: thread de comandos e thread de dados |
| `compilar.bat` | Compilação com GCC (MinGW-w64) |
| `arquivos_servidor/` | Pasta de exemplo servida |

## Compilação

```bat
compilar.bat
```

Visual Studio:

```bat
cl /utf-8 /W3 servidor.c protocolo.c
cl /utf-8 /W3 cliente.c protocolo.c
```

## Execução

```bat
servidor.exe arquivos_servidor
cliente.exe 127.0.0.1 joao
```

Servidor e cliente devem usar pastas diferentes (o `get` grava na pasta do cliente). Na primeira execução, liberar os dois programas no firewall.

## Comandos

`ls` · `get <arq>` · `put <arq>` · `delete <arq>` · `bin` · `ascii` · `quit` · `echo <texto>` (teste)

## Protocolo

```
[seq:4][cmd:1][len:4][payload:len]     seq e len em big-endian, len <= 4096
```

| Código | Nome | Código | Nome |
|---|---|---|---|
| 1 | LOGIN | 6 | BIN |
| 2 | PORTA | 7 | ASCII |
| 3 | QUIT | 8 | LS |
| 4 | GET | 9 | DELETE |
| 5 | PUT | 10 | ECHO |
| 100 | OK | 102 | DADOS |
| 101 | ERRO | 103 | FIM |

Transferência: o servidor conecta da porta 20000, envia (ou recebe, no PUT) pacotes `DADOS` com `seq` 0, 1, 2… e termina com `FIM`. O cliente fecha o canal de dados primeiro; a resposta `OK`/`ERRO` chega depois pelo canal de controle.
