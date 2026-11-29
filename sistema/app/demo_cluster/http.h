#ifndef DSM_HTTP_H
#define DSM_HTTP_H
#include "../../global/config.h"

#ifdef __cplusplus
extern "C" {
#endif

int http_iniciar(const config_t *config);
void http_detener(void);

#ifdef __cplusplus
}
#endif

#endif