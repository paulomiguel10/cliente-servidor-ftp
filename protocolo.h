/*
 * protocolo.h
 * Projeto RC 2026/S2 - Cliente/Servidor FTP (Windows)
 * João Vitor e Paulo Miguel
 *
 * Formato do pacote:  [seq:4][cmd:1][len:4][payload:len]
 * seq e len em ordem de rede (big-endian). len <= MAX_PAYLOAD.
 */
#ifndef PROTOCOLO_H
#define PROTOCOLO_H

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdint.h>
#include <stddef.h>

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

#define PORTA_CONTROLE  20001
#define PORTA_DADOS     20000
#define MIN_CLIENTES    2
#define MAX_CLIENTES    10
#define MAX_PAYLOAD     4096
#define MAX_NOME        64

/* cliente -> servidor */
enum {
    CMD_LOGIN  = 1,     /* payload: usuário        */
    CMD_PORTA  = 2,     /* payload: porta de dados */
    CMD_QUIT   = 3,
    CMD_GET    = 4,     /* payload: arquivo        */
    CMD_PUT    = 5,     /* payload: arquivo        */
    CMD_BIN    = 6,
    CMD_ASCII  = 7,
    CMD_LS     = 8,
    CMD_DELETE = 9,     /* payload: arquivo        */
    CMD_ECHO   = 10     /* payload: texto          */
};

/* servidor -> cliente */
enum {
    RESP_OK    = 100,
    RESP_ERRO  = 101,
    RESP_DADOS = 102,   /* bloco no canal de dados */
    RESP_FIM   = 103    /* fim da transferência    */
};

typedef struct {
    uint32_t seq;
    uint8_t  cmd;
    uint32_t len;
    char     payload[MAX_PAYLOAD + 1];   /* +1 para o '\0' */
} Pacote;

int  iniciar_winsock(void);
int  enviar_pacote(SOCKET fd, uint32_t seq, uint8_t cmd, const void *payload, uint32_t len);
int  enviar_texto(SOCKET fd, uint32_t seq, uint8_t cmd, const char *texto);
int  receber_pacote(SOCKET fd, Pacote *p);    /* 1 ok, 0 conexão fechada, -1 erro */
const char *nome_cmd(uint8_t cmd);

#endif
