# SO-Sistema-DSM

Instituto Tecnológico de Costa Rica	
			
Campus: Tecnológico Central Cartago 
Escuela: Ingeniería en Computación 
Curso:  IC-6600 Principios de Sistemas Operativos 
Asignación: Proyecto Sistema DSM - Entregable Final
Estudiantes: Helena María Vargas Quirós | 2024145198  
             Beatriz Rebeca Díaz Gómez | 2024090972
Fecha de entrega: 30 de noviembre del 2026
Profesor: M.Sc. Esteban Arias Méndez 


Proyecto de **Memoria Compartida Distribuida (DSM)** desarrollado en C/C++ para Linux. El sistema permite que varios equipos conectados por red compartan un espacio de memoria virtual mediante paginación bajo demanda y un protocolo de coherencia MSI simplificado (Modified, Shared, Invalid). La comunicación entre nodos utiliza sockets TCP; la administración local emplea hilos y mecanismos de protección de memoria.

El repositorio incluye una consola de pruebas del sistema DSM y dos aplicaciones de validación:

- **`app1` — Image Filter Engine:** procesa imágenes aplicando filtros y coordina el trabajo de los nodos mediante memoria compartida distribuida.
- **`huffman_cluster` — Huffman distribuido:** comprime un archivo en el nodo de origen y permite que los demás nodos recuperen y verifiquen los datos compartidos.

## Requisitos

- Linux en cada equipo participante.
- GCC/G++, Make y herramientas de compilación.
- Equipos conectados a la misma red y con comunicación TCP permitida en los puertos configurados.
- Una copia del repositorio en cada equipo.

Instalación de herramientas básicas en Debian/Ubuntu:

```bash
sudo apt update
sudo apt install -y build-essential make
```

## Configuración de los nodos

Editar `sistema/sistema.conf` y registrar las direcciones IP de todos los equipos en `nodos`, asignando un ID distinto a cada uno. Por ejemplo:

```ini
nodos=0:192.168.1.101,1:192.168.1.102
```

Las direcciones del ejemplo deben reemplazarse por las IP reales. Mantener el mismo archivo `sistema/sistema.conf` en todos los equipos. Revisar también los parámetros de memoria y los puertos antes de iniciar el clúster.

## Compilar y ejecutar

Los comandos se ejecutan desde la raíz del repositorio.

**Consola de pruebas DSM:**

```bash
make build/dsm_nodo
./build/dsm_nodo sistema/sistema.conf
```

**app1 — Image Filter Engine:**

```bash
make build/app1
./build/app1 sistema/sistema.conf
```

Iniciar el comando en todos los nodos. Esperar a que se conecten y, desde el nodo 0, seleccionar el filtro solicitado. Al terminar, el monitor HTTP permanece activo; abrir en el navegador la dirección indicada en la terminal. Escribir `salir` en cada terminal para cerrar la aplicación.

**Huffman distribuido:**

```bash
make build/huffman_cluster
./build/huffman_cluster sistema/sistema.conf archivo_original.txt
```

Iniciar el comando en todos los nodos, usando el archivo de entrada deseado. El nodo 0 funciona como origen y los demás nodos reciben y verifican los datos. Al terminar, el monitor HTTP permanece activo para consultar el navegador. Escribir `salir` en cada terminal para cerrar la aplicación.

## Documentación

La guía detallada de configuración, conexión de nodos, ejecución de las aplicaciones y diagnóstico se encuentra en [`manual_ejecucion.md`](manual_ejecucion.md).
