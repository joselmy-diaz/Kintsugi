// utils/base64.h contra el de OpenSSL: con él van las firmas de los tokens del
// demonio, así que tiene que dar los mismos bytes y no aceptar nada de más.
#include "utils/base64.h"
#include <openssl/evp.h>
#include <stdio.h>

static int fallos;
#define COMPROBAR(cond, ...) do { if (!(cond)) { fallos++; printf("  MAL  " __VA_ARGS__); putchar('\n'); } } while (0)

static int letra(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/';
}

// Base64 bien escrito: grupos de 4, letras, y '=' solo en los dos últimos sitios.
static int bien_escrito(const char* t) {
    size_t n = strlen(t);
    if (n % 4) return 0;
    for (size_t i = 0; i < n; i++)
        if (!letra(t[i]) && !(t[i] == '=' && (i == n - 1 || (i == n - 2 && t[n - 1] == '=')))) return 0;
    return 1;
}

// Se acepta justo lo bien escrito, y con los bytes de OpenSSL.
static void leer(const char* t) {
    size_t len = 12345, n = strlen(t);
    char* mio = base64_decode(t, &len);
    int bien = bien_escrito(t);
    COMPROBAR((mio != NULL) == bien, "\"%s\": %s", t, mio ? "accepted" : "rejected");
    if (mio && bien && n) {
        unsigned char suyo[1024];
        int r = EVP_DecodeBlock(suyo, (const unsigned char*)t, (int)n);
        size_t relleno = (size_t)(t[n - 1] == '=') + (size_t)(t[n - 2] == '=');
        COMPROBAR(r >= 0 && len == (size_t)r - relleno && memcmp(mio, suyo, len) == 0, "\"%s\": other bytes", t);
    }
    if (mio) COMPROBAR(mio[len] == '\0', "\"%s\": not terminated", t);
    free(mio);
}

int main(void) {
    // Todos los largos, con todos los bytes; ida y vuelta.
    unsigned char datos[512];
    for (size_t i = 0; i < sizeof datos; i++) datos[i] = (unsigned char)(i * 167 + 13);
    for (size_t n = 0; n <= sizeof datos; n++) {
        unsigned char suyo[1024];
        EVP_EncodeBlock(suyo, datos, (int)n);
        char* mio = base64_encode(datos, n);
        COMPROBAR(mio && strcmp(mio, n ? (char*)suyo : "") == 0, "encode of %zu bytes", n);
        size_t len = 0;
        char* vuelta = mio ? base64_decode(mio, &len) : NULL;
        COMPROBAR(vuelta && len == n && memcmp(vuelta, datos, n) == 0, "decode of %zu bytes", n);
        // Cortado por cualquier sitio cerca del final.
        for (size_t q = 1; mio && q <= 4 && strlen(mio) >= 1; q++) {
            mio[strlen(mio) - 1] = '\0';
            leer(mio);
        }
        free(vuelta);
        free(mio);
    }
    // Cualquier carácter en cualquier sitio de dos grupos.
    for (int sitio = 0; sitio < 8; sitio++)
        for (int c = 1; c < 256; c++) {
            char t[9] = "QUJDREVG";
            t[sitio] = (char)c;
            leer(t);
        }
    // Todas las combinaciones de relleno, espacios y letras.
    static const char RAROS[] = "A/=\n -";
    for (int i = 0; i < 6 * 6 * 6 * 6 * 6; i++) {
        char t[9] = "QUJ";
        for (int k = 0, resto = i; k < 5; k++, resto /= 6) t[3 + k] = RAROS[resto % 6];
        leer(t);
        leer(t + 3);
        leer(t + 4);
    }
    printf(fallos ? "%d failures\n" : "ok\n", fallos);
    return fallos != 0;
}
