// ============================================================
// api.c
// Implementa el API que coordina los servicios del sistema DSM.
// Integracion con el modulo de estadisticas.
// ============================================================

#include "api.h"
#include "../global/config.h"
#include "../global/logs/logs.h"

#include "../global/global.h"
#include "../servicios/asignacion/asig.h"
#include "../servicios/nodos/nodos.h"
#include "../servicios/paginador/pager.h"
#include "../servicios/estadisticas/stats.h"
#include "../red/puente.h"

#include <pthread.h>
#include <semaphore.h>
#include <errno.h>
#include <time.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>



// VARIABLES GLOBALES

static int initialized = 0;

static dsm_estado_t estado_local = {0};

static config_t configuracion;

static pthread_mutex_t mutex_api = PTHREAD_MUTEX_INITIALIZER;

// Errores independientes por hilo
static pthread_key_t error_key;
static pthread_once_t error_once = PTHREAD_ONCE_INIT;

static int pager_instalado = 0;
static puente_t puente_local = {0};
static int red_activa = 0;

/* Cada proceso tiene exclusion local y el nodo 0 coordina la global. */
#define MAX_LOCKS 256
static sem_t locks[MAX_LOCKS];



// ERRORES

static void error_key_create(void)
{
    pthread_key_create(&error_key, NULL);
}

static void set_error(status_t e)
{
    pthread_once(&error_once, error_key_create);
    pthread_setspecific(error_key, (void *)(intptr_t)e);
}

#define FALLO(e) do {            \
    status_t _dsm_error_tmp = (e); \
    set_error(_dsm_error_tmp);      \
    return _dsm_error_tmp;         \
} while (0)

#define REQUIERE_INIT() do { \
    if (!initialized) {      \
        FALLO(ERROR_NO_INIT);\
    }                        \
} while (0)



// LOCKS

static int locks_inicializar(void)
{
    for (int i = 0; i < MAX_LOCKS; ++i) {
        if (sem_init(&locks[i], 0, 1) != 0) {
            for (int j = 0; j < i; ++j) sem_destroy(&locks[j]);
            return -1;
        }
    }
    return 0;
}

static int esperar_semaforo(sem_t *semaforo)
{
    while (sem_wait(semaforo) != 0) {
        if (errno != EINTR) return -1;
    }
    return 0;
}


//CONVERSION DE ERRORES NODOS

static status_t convertir_error_nodos(nodos_resultado_t resultado)
{
    switch (resultado) {

        case NODOS_OK:
            return OK;

        case NODOS_ERROR_PARAMETROS:
            return ERROR_ARG;

        case NODOS_ERROR_MEMORIA:
            return ERROR_MEM;

        case NODOS_ERROR_SIN_INICIALIZAR:
        case NODOS_ERROR_YA_INICIALIZADO:
        case NODOS_ERROR_DUPLICADO:
        case NODOS_ERROR_NO_ENCONTRADO:
        case NODOS_ERROR_CAPACIDAD:
        case NODOS_ERROR_RELOJ:
        default:
            return ERROR_NODE;
    }
}



// CONVERSION DE ERRORES


static status_t convertir_error_asig(asig_resultado_t resultado)
{
    switch (resultado) {

        case ASIG_OK:
            return OK;

        case ASIG_ERROR_PARAMETROS:
            return ERROR_ARG;

        case ASIG_ERROR_INICIALIZADO:
            return ERROR_STATE;

        case ASIG_ERROR_MEMORIA:
        case ASIG_ERROR_SIN_ESPACIO:
        case ASIG_ERROR_SISTEMA:
            return ERROR_MEM;

        case ASIG_ERROR_NO_ENCONTRADO:
            return ERROR_ARG;

        default:
            return ERROR_MEM;
    }
}




// CONVERSION DE ERRORES DE ESTADISTICAS

static status_t convertir_error_stats(stats_resultado_t resultado)
{
    switch (resultado) {

        case STATS_OK:
            return OK;

        case STATS_ERROR_PARAMETROS:
            return ERROR_ARG;

        case STATS_ERROR_SIN_INICIALIZAR:
        case STATS_ERROR_YA_INICIALIZADO:
        case STATS_ERROR_BUFFER:
        case STATS_ERROR_RELOJ:
        default:
            return ERROR_STATS;
    }
}


// CONVERSION DE ERRORES DEL PAGER

static status_t convertir_error_pager(pager_resultado_t resultado)
{
    switch (resultado) {

        case PAGER_OK:
            return OK;

        case PAGER_ERROR_PARAMETROS:
        case PAGER_ERROR_NO_ASIGNADA:
            return ERROR_ARG;

        case PAGER_ERROR_SIN_DATOS:
        case PAGER_ERROR_COPIAS_REMOTAS:
            return ERROR_STATE;

        case PAGER_ERROR_SISTEMA:
        case PAGER_ERROR_YA_INSTALADO:
        case PAGER_ERROR_NO_INSTALADO:
        default:
            return ERROR_PAGER;
    }
}



static status_t convertir_error_puente(puente_resultado_t resultado)
{
    switch (resultado) {
        case PUENTE_OK: return OK;
        case PUENTE_ERROR_PARAMETROS: return ERROR_ARG;
        case PUENTE_ERROR_NODO: return ERROR_NODE;
        case PUENTE_ERROR_PAGINA: return ERROR_PAGER;
        case PUENTE_ERROR_INICIADO: return ERROR_STATE;
        default: return ERROR_RED;
    }
}

// INICIALIZACION

status_t sistema_init(const char *config_path)
{
    if (config_path == NULL) {
        FALLO(ERROR_ARG);
    }

    pthread_mutex_lock(&mutex_api);

    if (initialized) {
        pthread_mutex_unlock(&mutex_api);
        set_error(OK);
        return OK;
    }

    // 1. Leer configuracion
    if (config_cargar(config_path, &configuracion) != 0) {

        pthread_mutex_unlock(&mutex_api);
        FALLO(ERROR_CONFIG);
    }

    // 2. Inicializar logs
    if (logs_iniciar(configuracion.logArchivo,
                     configuracion.logLevel) != 0) {

        pthread_mutex_unlock(&mutex_api);
        FALLO(ERROR_CONFIG);
    }

    logs_escribir(LOG_INFO, "Iniciando sistema DSM");

    memset(&estado_local, 0, sizeof(estado_local));

    // 3. Inicializar memoria local
    asig_resultado_t resultado_asig =
        asig_tabla_inicializar(
            &estado_local,
            configuracion.nodo_id,
            configuracion.pageSize,
            configuracion.memoriaNodo
        );

    if (resultado_asig != ASIG_OK) {

        logs_escribir(LOG_ERROR,
                      "Error inicializando asignacion");

        logs_cerrar();

        pthread_mutex_unlock(&mutex_api);

        FALLO(convertir_error_asig(resultado_asig));
    }

    /* Los IDs de las paginas compartidas pueden superar la capacidad local.
       Solo se amplia la tabla logica, no la memoria aportada. */
    /* La tabla virtual debe admitir nodos que se unan despues del init.
       Reservar metadatos para el maximo no compromete memoria fisica. */
    uint64_t max_id = (uint64_t)estado_local.numero_paginas * DSM_MAX_NODOS;
    if (max_id > UINT32_MAX ||
        asig_tabla_ampliar(&estado_local, (uint32_t)max_id) != ASIG_OK) {
        asig_tabla_liberar(&estado_local);
        logs_cerrar();
        pthread_mutex_unlock(&mutex_api);
        FALLO(ERROR_MEM);
    }

    // 4. Inicializar tabla de nodos
    nodos_resultado_t resultado_nodos =
        nodos_tabla_inicializar(&estado_local);

    if (resultado_nodos != NODOS_OK) {

        logs_escribir(LOG_ERROR,
                      "Error inicializando nodos");

        asig_tabla_liberar(&estado_local);
        logs_cerrar();

        pthread_mutex_unlock(&mutex_api);

        FALLO(convertir_error_nodos(resultado_nodos));;
    }

    // 5. Registrar el nodo local
    dsm_nodo_t nodo_local = {0};

    nodo_local.nodo_id = configuracion.nodo_id;

    strncpy(nodo_local.ip,
            configuracion.ip_local,
            sizeof(nodo_local.ip) - 1);

    nodo_local.puerto_pages = configuracion.puertoPages;
    nodo_local.puerto_nodos = configuracion.puertoNodos;
    nodo_local.puerto_heartbeat = configuracion.puertoHeartbeat;

    nodo_local.memoria_total = configuracion.memoriaNodo;
    nodo_local.memoria_libre = configuracion.memoriaNodo;

    nodo_local.estado = DSM_NODO_CONECTADO;

    resultado_nodos =
        nodos_registrar(&estado_local, &nodo_local);

    if (resultado_nodos != NODOS_OK) {

        logs_escribir(LOG_ERROR,
                      "Error registrando nodo local");

        nodos_tabla_liberar(&estado_local);
        asig_tabla_liberar(&estado_local);
        logs_cerrar();

        pthread_mutex_unlock(&mutex_api);

        FALLO(convertir_error_nodos(resultado_nodos));;
    }

    // 6. Instalar manejador de fallos de pagina
    pager_resultado_t resultado_pager =
        pager_fallos_instalar(&estado_local);

    if (resultado_pager != PAGER_OK) {

        logs_escribir(
            LOG_ERROR,
            "Error instalando pager. Codigo: %d",
            resultado_pager
        );

        nodos_tabla_liberar(&estado_local);
        asig_tabla_liberar(&estado_local);
        logs_cerrar();

        pthread_mutex_unlock(&mutex_api);

        FALLO(convertir_error_pager(resultado_pager));
    }

    pager_instalado = 1;

    // 7. Inicializar estadisticas
    stats_resultado_t resultado_stats =
        stats_inicializar();

    if (resultado_stats != STATS_OK) {

        logs_escribir(LOG_ERROR,
                      "Error inicializando estadisticas");

        pager_fallos_desinstalar();
        pager_instalado = 0;

        nodos_tabla_liberar(&estado_local);
        asig_tabla_liberar(&estado_local);
        logs_cerrar();

        pthread_mutex_unlock(&mutex_api);

        FALLO(convertir_error_stats(resultado_stats));
    }

    // 8. Inicializar los semaforos locales.
    if (locks_inicializar() != 0) {
        stats_liberar();
        pager_fallos_desinstalar();
        pager_instalado = 0;
        nodos_tabla_liberar(&estado_local);
        asig_tabla_liberar(&estado_local);
        logs_cerrar();
        pthread_mutex_unlock(&mutex_api);
        FALLO(ERROR_MEM);
    }

    // 9. Marcar sistema como inicializado
    initialized = 1;

    logs_escribir(LOG_INFO, "Nodo %u iniciado correctamente", estado_local.nodo_id);

    pthread_mutex_unlock(&mutex_api);

    set_error(OK);

    return OK;
}



/* Se ejecuta desde el hilo del paginador, no desde el manejador SIGSEGV. */
static int resolver_pagina_por_red(void *contexto, uint32_t pagina_id,
                                  dsm_msi_t estado_previo)
{
    (void)contexto;
    if (!red_activa || pagina_id >= estado_local.numero_paginas) {
        return -1;
    }
    dsm_pagina_t *pagina = &estado_local.tabla_paginas[pagina_id];
    if (!pagina->ocupada) {
        return -1;
    }
    if (estado_previo == DSM_INVALID) {
        uint32_t fuente = pagina->nodo_origen;
        if (fuente == estado_local.nodo_id) {
            fuente = pagina->nodo_exclusivo;
        }
        if (fuente >= DSM_MAX_NODOS || fuente == estado_local.nodo_id) {
            return -1;
        }
        puente_resultado_t r = puente_pedir_pagina(&puente_local, fuente,
                                                   pagina_id);
        if (r != PUENTE_OK) {
            fprintf(stderr, "[DSM] Fallo PAGE_REQUEST: pagina=%u fuente=%u resultado=%d estado=%d\n",
                    pagina_id, fuente, r, estado_previo);
        }
        return r == PUENTE_OK ? 0 : -1;
    }
    if (estado_previo == DSM_SHARED &&
        pagina->nodo_origen != estado_local.nodo_id) {
        return puente_pedir_escritura(&puente_local, pagina->nodo_origen,
                                      pagina_id) == PUENTE_OK ? 0 : -1;
    }
    if (estado_previo == DSM_SHARED &&
        pagina->nodo_origen == estado_local.nodo_id) {
        uint64_t otras = pagina->nodos_con_copia &
                         ~(UINT64_C(1) << estado_local.nodo_id);
        for (uint32_t id = 0; id < DSM_MAX_NODOS; ++id) {
            if ((otras & (UINT64_C(1) << id)) != 0 &&
                puente_invalidar_copia(&puente_local, id, pagina_id) != PUENTE_OK) {
                return -1;
            }
        }
        return pager_cambiar_estado(&estado_local, pagina_id,
                                    DSM_MODIFIED) == PAGER_OK ? 0 : -1;
    }
    return -1;
}

/* La red se activa por separado para conservar el modo local de prueba. */
status_t sistema_red_iniciar(void)
{
    REQUIERE_INIT();
    pthread_mutex_lock(&mutex_api);
    puente_resultado_t r = puente_iniciar(&puente_local, &estado_local,
                                         &configuracion);
    if (r == PUENTE_OK) {
        red_activa = 1;
        pager_fallos_configurar_resolucion(resolver_pagina_por_red, NULL);
    }
    pthread_mutex_unlock(&mutex_api);
    FALLO(convertir_error_puente(r));
}

status_t sistema_red_unirse(const char *ip, uint16_t puerto_nodos)
{
    REQUIERE_INIT();
    if (!red_activa) {
        FALLO(ERROR_RED);
    }
    FALLO(convertir_error_puente(
        puente_unirse(&puente_local, ip, puerto_nodos)));
}

status_t sistema_red_heartbeat(uint32_t nodo_id)
{
    REQUIERE_INIT();
    if (!red_activa) {
        FALLO(ERROR_RED);
    }
    FALLO(convertir_error_puente(
        puente_enviar_heartbeat(&puente_local, nodo_id)));
}

status_t sistema_red_pedir_pagina(uint32_t nodo_id, uint32_t pagina_id)
{
    REQUIERE_INIT();
    if (!red_activa) {
        FALLO(ERROR_RED);
    }
    FALLO(convertir_error_puente(
        puente_pedir_pagina(&puente_local, nodo_id, pagina_id)));
}

status_t sistema_red_invalidar_copia(uint32_t nodo_id, uint32_t pagina_id)
{
    REQUIERE_INIT();
    if (!red_activa) {
        FALLO(ERROR_RED);
    }
    FALLO(convertir_error_puente(
        puente_invalidar_copia(&puente_local, nodo_id, pagina_id)));
}

status_t sistema_red_verificar_nodos(uint32_t *nuevos_caidos)
{
    REQUIERE_INIT();
    if (!red_activa) {
        FALLO(ERROR_RED);
    }
    FALLO(convertir_error_puente(
        puente_verificar_heartbeat(&puente_local, nuevos_caidos)));
}

status_t sistema_red_detener(void)
{
    REQUIERE_INIT();
    pthread_mutex_lock(&mutex_api);
    if (red_activa) {
        pager_fallos_configurar_resolucion(NULL, NULL);
        puente_detener(&puente_local);
        red_activa = 0;
    }
    pthread_mutex_unlock(&mutex_api);
    FALLO(OK);
}

// RESERVAR MEMORIA


/* Los segmentos remotos son contiguos, pero pueden tener distintos nodos
   de respaldo. Cada solicitud MEM_REQUEST debe tener su MEM_FREE simetrico. */
typedef struct {
    uint32_t nodo;
    uint32_t inicio;
    uint32_t paginas;
} tramo_remoto_t;

/* Revertir reservas aceptadas cuando no alcanza el conjunto de nodos. */
static void revertir_tramos(uint64_t proceso_id,
                          const tramo_remoto_t *tramos, uint32_t cantidad)
{
    for (uint32_t i = 0; i < cantidad; ++i) {
        (void)puente_liberar_memoria(&puente_local, tramos[i].nodo,
             proceso_id, tramos[i].inicio, tramos[i].paginas);
    }
}

/* Las paginas mantienen su nodo de respaldo aun despues de recuperar
   o modificar una copia. Agrupar paginas contiguas por origen. */
static int liberar_respaldo_remoto(const dsm_asignacion_t *asignacion)
{
    uint32_t fisicas = (uint32_t)(estado_local.memoria_total /
                                   estado_local.tamano_pagina);
    uint32_t fin = asignacion->pagina_inicio + asignacion->cantidad_paginas;
    uint32_t i = asignacion->pagina_inicio > fisicas
                 ? asignacion->pagina_inicio : fisicas;
    while (i < fin) {
        uint32_t nodo = estado_local.tabla_paginas[i].nodo_respaldo;
        uint32_t inicio = i;
        while (i < fin && estado_local.tabla_paginas[i].nodo_respaldo == nodo)
            ++i;
        if (nodo == estado_local.nodo_id || nodo >= DSM_MAX_NODOS ||
            puente_liberar_memoria(&puente_local, nodo,
               asignacion->proceso_id, inicio, i - inicio) != PUENTE_OK)
            return -1;
    }
    return 0;
}

void *sistema_alloc(size_t size)
{
    if (!initialized) {
        set_error(ERROR_NO_INIT);
        return NULL;
    }
    if (size == 0) {
        set_error(ERROR_ARG);
        return NULL;
    }

    pthread_mutex_lock(&mutex_api);
    void *puntero = NULL;
    /* PID solo no identifica globalmente a un proceso entre computadoras. */
    uint64_t proceso_id = ((uint64_t)estado_local.nodo_id + 1u) << 32;
    proceso_id |= (uint32_t)getpid();
    asig_resultado_t resultado =
        asig_memoria_reservar(&estado_local, proceso_id, size, &puntero);

    if (resultado == ASIG_ERROR_SIN_ESPACIO && red_activa) {
        asig_plan_mixto_t plan;
        if (asig_plan_mixto(&estado_local, size, &plan) == ASIG_OK) {
            uint32_t *nodos_origen = calloc(plan.remotas, sizeof(*nodos_origen));
            tramo_remoto_t tramos[DSM_MAX_NODOS] = {{0}};
            uint32_t tramos_usados = 0;
            uint32_t restantes = plan.remotas;
            uint32_t pagina = plan.inicio + plan.locales;
            if (nodos_origen != NULL) {
                for (uint32_t id = 0; id < DSM_MAX_NODOS && restantes; ++id) {
                    if (id == estado_local.nodo_id) continue;
                    dsm_nodo_t remoto;
                    if (nodos_obtener(&estado_local, id, &remoto) != NODOS_OK ||
                        remoto.estado != DSM_NODO_CONECTADO) continue;
                    uint32_t maximo = (uint32_t)(remoto.memoria_libre /
                                                  estado_local.tamano_pagina);
                    if (maximo > restantes) maximo = restantes;
                    /* Si el dato de memoria libre esta desactualizado, el
                       servidor puede rechazar el lote; probar uno menor. */
                    uint32_t lote = maximo;
                    while (lote > 0 &&
                           puente_reservar_memoria(&puente_local, id,
                              proceso_id, pagina, lote) != PUENTE_OK) {
                        lote /= 2;
                    }
                    if (lote == 0) continue;
                    tramos[tramos_usados++] = (tramo_remoto_t){id, pagina, lote};
                    for (uint32_t j = 0; j < lote; ++j)
                        nodos_origen[plan.remotas - restantes + j] = id;
                    pagina += lote;
                    restantes -= lote;
                }
                if (restantes == 0) {
                    resultado = asig_memoria_reservar_mixta_por_nodo(
                        &estado_local, proceso_id, &plan, nodos_origen, &puntero);
                }
                if (resultado != ASIG_OK || restantes != 0)
                    revertir_tramos(proceso_id, tramos, tramos_usados);
                free(nodos_origen);
            }
        }
    }
    pthread_mutex_unlock(&mutex_api);

    if (resultado != ASIG_OK) {
        status_t error = convertir_error_asig(resultado);
        set_error(error);
        logs_escribir(LOG_ERROR, "Error reservando %zu bytes. Codigo ASIG: %d",
                      size, resultado);
        return NULL;
    }

    if (stats_registrar(STATS_SOLICITUD_MEMORIA) != STATS_OK) {
        pthread_mutex_lock(&mutex_api);
        for (uint32_t i = 0; i < estado_local.numero_paginas; ++i) {
            const dsm_asignacion_t *a = &estado_local.tabla_asignaciones[i];
            if (a->cantidad_paginas && a->base_virtual == (uintptr_t)puntero &&
                a->nodo_solicitante != estado_local.nodo_id && red_activa) {
                (void)liberar_respaldo_remoto(a);
                break;
            }
        }
        (void)asig_memoria_liberar(&estado_local, puntero);
        pthread_mutex_unlock(&mutex_api);
        set_error(ERROR_STATS);
        return NULL;
    }
    logs_escribir(LOG_INFO, "Reserva de %zu bytes realizada correctamente", size);
    set_error(OK);
    return puntero;
}


// ESPERAR A QUE LOS NODOS ESTEN LISTOS

status_t sistema_wait_ready(void)
{
    REQUIERE_INIT();

    /* Si hay una lista configurada, deben estar todos sus nodos presentes.
       Para el modo de pruebas sin lista, basta que el nodo local exista. */
    for (uint32_t i = 0; i < configuracion.cantidad_nodos; ++i) {
        dsm_nodo_t nodo;
        uint32_t id = configuracion.nodos[i].id;
        if (nodos_obtener(&estado_local, id, &nodo) != NODOS_OK ||
            nodo.estado != DSM_NODO_CONECTADO) {
            FALLO(ERROR_NODE);
        }
    }
    dsm_nodo_t local;
    if (nodos_obtener(&estado_local, estado_local.nodo_id, &local) != NODOS_OK ||
        local.estado != DSM_NODO_CONECTADO) FALLO(ERROR_NODE);
    FALLO(OK);
}

// BARRERA ENTRE TODOS LOS NODOS CONECTADOS
status_t sistema_block_all(void)
{
    REQUIERE_INIT();
    if (sistema_wait_ready() != OK) FALLO(ERROR_NODE);
    if (!red_activa) {
        /* Sin red solo existe el proceso local. */
        FALLO(OK);
    }
    FALLO(convertir_error_puente(puente_barrera_global(&puente_local)));
}

// LOCKS LOCALES Y DISTRIBUIDOS
status_t sistema_lock(int lock_id)
{
    REQUIERE_INIT();
    if (lock_id < 0 || lock_id >= MAX_LOCKS) FALLO(ERROR_ARG);
    if (esperar_semaforo(&locks[lock_id]) != 0) FALLO(ERROR_STATE);
    if (red_activa) {
        puente_resultado_t r = puente_lock_global(&puente_local, (uint32_t)lock_id);
        if (r != PUENTE_OK) {
            sem_post(&locks[lock_id]);
            FALLO(convertir_error_puente(r));
        }
    }
    FALLO(OK);
}

status_t sistema_unlock(int lock_id)
{
    REQUIERE_INIT();
    if (lock_id < 0 || lock_id >= MAX_LOCKS) FALLO(ERROR_ARG);
    if (red_activa) {
        puente_resultado_t r = puente_unlock_global(&puente_local, (uint32_t)lock_id);
        if (r != PUENTE_OK) FALLO(convertir_error_puente(r));
    }
    if (sem_post(&locks[lock_id]) != 0) FALLO(ERROR_STATE);
    FALLO(OK);
}



// LIBERAR MEMORIA



status_t sistema_free(void *puntero)
{
    REQUIERE_INIT();

    if (puntero == NULL) {
        FALLO(ERROR_ARG);
    }

    pthread_mutex_lock(&mutex_api);

    /* Liberar los tramos de cada nodo antes de desmapear la region. */
    for (uint32_t i = 0; i < estado_local.numero_paginas; ++i) {
        const dsm_asignacion_t *a = &estado_local.tabla_asignaciones[i];
        if (a->cantidad_paginas && a->base_virtual == (uintptr_t)puntero &&
            a->nodo_solicitante != estado_local.nodo_id) {
            if (!red_activa || liberar_respaldo_remoto(a) != 0) {
                pthread_mutex_unlock(&mutex_api);
                FALLO(ERROR_RED);
            }
            break;
        }
    }

    asig_resultado_t resultado =
        asig_memoria_liberar(&estado_local, puntero);

    pthread_mutex_unlock(&mutex_api);

    if (resultado != ASIG_OK) {

        status_t error = convertir_error_asig(resultado);

        set_error(error);

        logs_escribir(
            LOG_ERROR,
            "Error liberando memoria. Codigo ASIG: %d",
            resultado
        );

        return error;
    }

    /* Registrar liberacion */
    stats_resultado_t resultado_stats =
        stats_registrar(STATS_LIBERACION_MEMORIA);

    if (resultado_stats != STATS_OK) {
        FALLO(ERROR_STATS);
    }

    logs_escribir(
        LOG_INFO,
        "Memoria liberada correctamente"
    );

    set_error(OK);

    return OK;
}



// FINALIZAR SISTEMA


status_t sistema_finalize(void)
{
    REQUIERE_INIT();

    pthread_mutex_lock(&mutex_api);

    logs_escribir(LOG_INFO, "Finalizando nodo DSM");

    /* Detener los servidores antes de liberar las tablas. */
    if (red_activa) {
        pager_fallos_configurar_resolucion(NULL, NULL);
        puente_detener(&puente_local);
        red_activa = 0;
    }

    // 1. Desinstalar manejador de fallos
    if (pager_instalado) {

        pager_resultado_t resultado_pager = pager_fallos_desinstalar();

        if (resultado_pager != PAGER_OK) {

            pthread_mutex_unlock(&mutex_api);

            FALLO(convertir_error_pager(resultado_pager));
        }

        pager_instalado = 0;
    }

    // 2. Liberar los semaforos y las estadisticas.
    for (int i = 0; i < MAX_LOCKS; ++i) sem_destroy(&locks[i]);
    stats_liberar();

    // 3. Liberar tabla de nodos
    nodos_tabla_liberar(&estado_local);

    // 4. Liberar memoria y asignaciones
    asig_tabla_liberar(&estado_local);

    // 5. Marcar sistema como finalizado
    initialized = 0;

    logs_escribir(LOG_INFO, "Sistema DSM finalizado");

    logs_cerrar();

    pthread_mutex_unlock(&mutex_api);

    set_error(OK);

    return OK;
}



// CONSULTAS de IDENTIFICACION DE NODOS

int sistema_node_id(void)
{
    if (!initialized) {
        set_error(ERROR_NO_INIT);
        return -1;
    }

    set_error(OK);

    return (int)estado_local.nodo_id;
}


int sistema_node_cantidad(void)
{
    if (!initialized) {
        set_error(ERROR_NO_INIT);
        return -1;
    }

    uint32_t cantidad = 0;

    if (nodos_contar_conectados(&estado_local, &cantidad) != NODOS_OK) {

        set_error(ERROR_NODE);

        return -1;
    }

    set_error(OK);

    return (int)cantidad;
}



status_t sistema_node_info(int node_id, node_info_t *out)
{
    REQUIERE_INIT();

    if (out == NULL || node_id < 0 ||
        (uint32_t)(uint32_t)node_id >= DSM_MAX_NODOS) {
        FALLO(ERROR_ARG);
    }

    dsm_nodo_t nodo;

    nodos_resultado_t resultado =
        nodos_obtener(
            &estado_local,
            (uint32_t)node_id,
            &nodo
        );

    if (resultado != NODOS_OK) {
        FALLO(convertir_error_nodos(resultado));
    }

    memset(out, 0, sizeof(*out));

    out->nodo_id = nodo.nodo_id;

    memcpy(out->ip, nodo.ip, sizeof(out->ip));
    out->ip[sizeof(out->ip) - 1] = '\0';

    out->puerto_pages = nodo.puerto_pages;
    out->puerto_nodos = nodo.puerto_nodos;
    out->puerto_heartbeat = nodo.puerto_heartbeat;

    out->memoria_total = nodo.memoria_total;
    out->memoria_libre = nodo.memoria_libre;

    out->estado = nodo.estado;

    out->ultimo_heartbeat_ms =
        nodo.ultimo_heartbeat_ms;

    set_error(OK);

    return OK;
}


// ESTADISTICAS


status_t sistema_stats(int node_id, stats_t *out)
{
    REQUIERE_INIT();

    if (out == NULL) {
        FALLO(ERROR_ARG);
    }

    stats_snapshot_t snapshot;
    uint64_t total = estado_local.memoria_total;
    uint64_t libre = estado_local.memoria_libre;

    if (node_id == (int)estado_local.nodo_id) {
        stats_resultado_t resultado = stats_obtener(&snapshot);
        if (resultado != STATS_OK) {
            FALLO(convertir_error_stats(resultado));
        }
    } else {
        if (!red_activa || node_id < 0 || (uint32_t)node_id >= DSM_MAX_NODOS) {
            FALLO(ERROR_NODE);
        }
        dsm_nodo_t remoto;
        if (nodos_obtener(&estado_local, (uint32_t)node_id, &remoto) != NODOS_OK ||
            remoto.estado != DSM_NODO_CONECTADO) {
            FALLO(ERROR_NODE);
        }
        /* Mantener el mismo desplazamiento entre puertoNodos y
           puertoConsulta en equipos y procesos con puertos distintos. */
        int consulta = (int)remoto.puerto_nodos +
                       (int)configuracion.puertoConsulta -
                       (int)configuracion.puertoNodos;
        if (consulta <= 0 || consulta > UINT16_MAX) FALLO(ERROR_CONFIG);
        puente_resultado_t r = puente_consultar_stats(&puente_local,
            (uint32_t)node_id, (uint16_t)consulta, &snapshot);
        if (r != PUENTE_OK) {
            FALLO(convertir_error_puente(r));
        }
        dsm_nodo_t actualizado;
        if (puente_consultar_nodo(&puente_local, (uint32_t)node_id,
                                 &actualizado) == PUENTE_OK) {
            total = actualizado.memoria_total;
            libre = actualizado.memoria_libre;
        } else {
            total = remoto.memoria_total;
            libre = remoto.memoria_libre;
        }
    }

    memset(out, 0, sizeof(*out));

    
    // Fallos de pagina
    
    out->faults_pagina =
        snapshot.contadores[STATS_FALLO_LECTURA] +
        snapshot.contadores[STATS_FALLO_ESCRITURA];

    
    // Transferencias de paginas
    
    out->paginas_enviadas =
        snapshot.contadores[STATS_PAGINA_ENVIADA];

    out->paginas_recibidas =
        snapshot.contadores[STATS_PAGINA_RECIBIDA];

    
    // Invalidaciones
    
    out->invalidadas =
        snapshot.contadores[STATS_INVALIDACION_ENVIADA] +
        snapshot.contadores[STATS_INVALIDACION_RECIBIDA];

    
    // Operaciones de memoria

    out->solicitudes_memoria =
        snapshot.contadores[STATS_SOLICITUD_MEMORIA];

    out->liberaciones_memoria =
        snapshot.contadores[STATS_LIBERACION_MEMORIA];

    
    // Estadisticas de red

    out->errores_red =
        snapshot.contadores[STATS_ERROR_RED];

    out->bytes_enviados =
        snapshot.contadores[STATS_BYTES_ENVIADOS];

    out->bytes_recibidos =
        snapshot.contadores[STATS_BYTES_RECIBIDOS];

    
    // Tiempo de actividad
    
    out->uptime_ms = snapshot.uptime_ms;

    
    // Latencia de fallos de pagina
    
    out->latencia_muestras = snapshot.latencia_muestras;

    out->latencia_maxima_us = snapshot.latencia_max_us;

    if (snapshot.latencia_muestras > 0) {

        out->latencia_promedio_us =
            snapshot.latencia_total_us /
            snapshot.latencia_muestras;
    }

    
    // Memoria

    out->mem_total = (size_t)total;

    out->mem_usada = (size_t)(total >= libre ? total - libre : 0);

    set_error(OK);

    return OK;
}



// IMPRIMIR NODOS


void sistema_print_nodes(void)
{
    if (!initialized) {
        set_error(ERROR_NO_INIT);
        return;
    }

    printf("\n========== NODOS DSM ==========\n");

    uint32_t encontrados = 0;

    for (uint32_t id = 0; id < DSM_MAX_NODOS; ++id) {

        node_info_t nodo;

        status_t resultado =
            sistema_node_info((int)id, &nodo);

        if (resultado != OK) {
            continue;
        }

        printf("Nodo ID: %u\n", nodo.nodo_id);

        printf("IP: %s\n", nodo.ip);

        printf("Puerto Pages: %u\n", nodo.puerto_pages);

        printf("Puerto Nodos: %u\n", nodo.puerto_nodos);

        printf("Puerto Heartbeat: %u\n",
               nodo.puerto_heartbeat);

        printf("Estado: %s\n",
               nodo.estado == DSM_NODO_CONECTADO
               ? "CONECTADO"
               : "DESCONECTADO");

        printf("Memoria total: %llu\n",
               (unsigned long long)nodo.memoria_total);

        printf("Memoria libre: %llu\n",
               (unsigned long long)nodo.memoria_libre);

        printf("Ultimo heartbeat: %llu ms\n",
               (unsigned long long)nodo.ultimo_heartbeat_ms);

        printf("--------------------------------\n");

        encontrados++;
    }

    printf("Nodos encontrados: %u\n", encontrados);

    printf("===============================\n");

    set_error(OK);
}



// IMPRIMIR TABLA DE PAGINAS

status_t sistema_consultar_paginas(int node_id, page_info_t **paginas,
                                  size_t *cantidad)
{
    REQUIERE_INIT();
    if (paginas == NULL || cantidad == NULL || node_id < 0 ||
        (uint32_t)node_id >= DSM_MAX_NODOS) FALLO(ERROR_ARG);
    *paginas = NULL;
    *cantidad = 0;
    dsm_pagina_t *copia = NULL;
    size_t total = 0;
    if (node_id == (int)estado_local.nodo_id) {
        pthread_mutex_lock(&mutex_api);
        for (uint32_t i = 0; i < estado_local.numero_paginas; ++i)
            if (estado_local.tabla_paginas[i].ocupada) ++total;
        copia = calloc(total ? total : 1, sizeof(*copia));
        if (copia != NULL) {
            size_t j = 0;
            for (uint32_t i = 0; i < estado_local.numero_paginas; ++i)
                if (estado_local.tabla_paginas[i].ocupada)
                    copia[j++] = estado_local.tabla_paginas[i];
        }
        pthread_mutex_unlock(&mutex_api);
        if (copia == NULL) FALLO(ERROR_MEM);
    } else {
        if (!red_activa) FALLO(ERROR_RED);
        puente_resultado_t r = puente_consultar_paginas(&puente_local,
                                    (uint32_t)node_id, &copia, &total);
        if (r != PUENTE_OK) FALLO(convertir_error_puente(r));
    }
    page_info_t *resultado = calloc(total ? total : 1, sizeof(*resultado));
    if (resultado == NULL) { free(copia); FALLO(ERROR_MEM); }
    for (size_t i = 0; i < total; ++i) {
        resultado[i].pagina_id = copia[i].pagina_id;
        resultado[i].proceso_id = copia[i].proceso_id;
        resultado[i].nodo_origen = copia[i].nodo_origen;
        resultado[i].nodo_respaldo = copia[i].nodo_respaldo;
        resultado[i].nodo_exclusivo = copia[i].nodo_exclusivo;
        resultado[i].version = copia[i].version;
        resultado[i].nodos_con_copia = copia[i].nodos_con_copia;
        resultado[i].estado_msi = (page_state_t)copia[i].estado_msi;
    }
    free(copia);
    *paginas = resultado;
    *cantidad = total;
    set_error(OK);
    return OK;
}

status_t sistema_stats_global(stats_t *total, uint32_t *nodos_consultados)
{
    REQUIERE_INIT();
    if (total == NULL || nodos_consultados == NULL) FALLO(ERROR_ARG);
    memset(total, 0, sizeof(*total));
    *nodos_consultados = 0;
    for (uint32_t i = 0; i < DSM_MAX_NODOS; ++i) {
        node_info_t nodo;
        if (sistema_node_info((int)i, &nodo) != OK || !nodo.estado)
            continue;
        stats_t snap;
        if (sistema_stats((int)i, &snap) != OK) continue;
        total->faults_pagina += snap.faults_pagina;
        total->paginas_enviadas += snap.paginas_enviadas;
        total->paginas_recibidas += snap.paginas_recibidas;
        total->invalidadas += snap.invalidadas;
        total->solicitudes_memoria += snap.solicitudes_memoria;
        total->liberaciones_memoria += snap.liberaciones_memoria;
        total->errores_red += snap.errores_red;
        total->bytes_enviados += snap.bytes_enviados;
        total->bytes_recibidos += snap.bytes_recibidos;
        total->mem_total += snap.mem_total;
        total->mem_usada += snap.mem_usada;
        ++*nodos_consultados;
    }
    if (*nodos_consultados == 0) FALLO(ERROR_STATS);
    set_error(OK);
    return OK;
}

void sistema_print_page_table(int node_id)
{
    page_info_t *paginas = NULL;
    size_t cantidad = 0;
    if (sistema_consultar_paginas(node_id, &paginas, &cantidad) != OK) {
        printf("No se pudo consultar la tabla del nodo %d.\n", node_id);
        return;
    }
    printf("\n========== TABLA DE PAGINAS - NODO %d ==========\n", node_id);
    printf("ID     Proceso          MSI       Origen  Respaldo  Version\n");
    for (size_t i = 0; i < cantidad; ++i) {
        const page_info_t *p = &paginas[i];
        const char *estado = p->estado_msi == PAGE_SHARED ? "SHARED" :
            (p->estado_msi == PAGE_MODIFIED ? "MODIFIED" : "INVALID");
        printf("%-6u %-16llu %-9s %-7u %-9u %u\n",
            p->pagina_id, (unsigned long long)p->proceso_id, estado,
            p->nodo_origen, p->nodo_respaldo, p->version);
    }
    printf("Total de paginas ocupadas: %zu\n", cantidad);
    free(paginas);
    set_error(OK);
}

void sistema_print_global_page_table(void)
{
    if (!initialized) { set_error(ERROR_NO_INIT); return; }
    for (uint32_t id = 0; id < DSM_MAX_NODOS; ++id) {
        node_info_t nodo;
        if (sistema_node_info((int)id, &nodo) != OK || !nodo.estado)
            continue;
        sistema_print_page_table((int)id);
    }
    set_error(OK);
}

/* Una reserva puede abarcar varias paginas; se registran juntas para que
   la aplicacion no tenga que invalidarlas una por una. */
status_t sistema_region_remota(void *base, uint32_t nodo_origen)
{
    REQUIERE_INIT();
    pthread_mutex_lock(&mutex_api);
    pager_resultado_t resultado = pager_region_remota(&estado_local, base,
                                                     nodo_origen);
    pthread_mutex_unlock(&mutex_api);
    FALLO(convertir_error_pager(resultado));
}

// CAMBIAR ESTADO MSI DE UNA PAGINA

status_t sistema_page_set_state( uint32_t pagina_id, page_state_t nuevo_estado)
{
    REQUIERE_INIT();

    dsm_msi_t estado_pager;

    switch (nuevo_estado) {

        case PAGE_INVALID:
            estado_pager = DSM_INVALID;
            break;

        case PAGE_SHARED:
            estado_pager = DSM_SHARED;
            break;

        case PAGE_MODIFIED:
            estado_pager = DSM_MODIFIED;
            break;

        default:
            FALLO(ERROR_ARG);
    }

    pthread_mutex_lock(&mutex_api);

    pager_resultado_t resultado =
        pager_cambiar_estado(
            &estado_local,
            pagina_id,
            estado_pager
        );

    pthread_mutex_unlock(&mutex_api);

    if (resultado != PAGER_OK) {

        status_t error = convertir_error_pager(resultado);

        logs_escribir(
            LOG_ERROR,
            "Error cambiando estado MSI de pagina %u. Codigo: %d",
            pagina_id,
            resultado
        );

        set_error(error);

        return error;
    }

    logs_escribir(
        LOG_INFO,
        "Estado MSI de pagina %u actualizado",
        pagina_id
    );

    set_error(OK);

    return OK;
}


status_t sistema_page_registrar_origen(uint32_t pagina_id, uint32_t nodo_origen)
{
    REQUIERE_INIT();
    pthread_mutex_lock(&mutex_api);
    pager_resultado_t r = pager_registrar_origen(&estado_local, pagina_id,
                                                 nodo_origen);
    pthread_mutex_unlock(&mutex_api);
    FALLO(convertir_error_pager(r));
}


// CONSULTAR ESTADO MSI DE UNA PAGINA

status_t sistema_page_get_state( uint32_t pagina_id, page_state_t *estado)
{
    REQUIERE_INIT();

    if (estado == NULL) {
        FALLO(ERROR_ARG);
    }

    dsm_msi_t estado_pager;

    pthread_mutex_lock(&mutex_api);

    pager_resultado_t resultado =
        pager_consultar_estado(
            &estado_local,
            pagina_id,
            &estado_pager
        );

    pthread_mutex_unlock(&mutex_api);

    if (resultado != PAGER_OK) {

        FALLO(convertir_error_pager(resultado));
    }

    switch (estado_pager) {

        case DSM_INVALID:
            *estado = PAGE_INVALID;
            break;

        case DSM_SHARED:
            *estado = PAGE_SHARED;
            break;

        case DSM_MODIFIED:
            *estado = PAGE_MODIFIED;
            break;

        default:
            FALLO(ERROR_PAGER);
    }

    set_error(OK);

    return OK;
}


// ULTIMO ERROR

status_t sistema_last_error(void)
{
    pthread_once(&error_once, error_key_create);

    return (status_t)(intptr_t)pthread_getspecific(error_key);
}
