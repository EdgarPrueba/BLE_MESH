#include <Arduino.h>
#include <bluefruit.h>

/************************************************************
 *  BLE Pseudomesh – Definiciones base
 *
 *  Este archivo implementa un protocolo mesh experimental
 *  sobre BLE Advertising (sin conexiones).
 *
 *  Cada nodo puede:
 *   - Enviar paquetes (originador)
 *   - Reenviar paquetes (router)
 *   - Recibir paquetes (destino)
 *
 *  El mesh utiliza Manufacturer Specific Data con un
 *  Company ID propio para filtrar paquetes válidos.
 ************************************************************/

/**
 * Tamaño del cache de mensajes ya vistos.
 *
 * Se utiliza para evitar:
 *  - Procesar duplicados (BLE advertising repite paquetes)
 *  - Loops de reenvío entre nodos
 *
 * El cache almacena los últimos SEEN_CACHE_SIZE mensajes
 * únicos identificados por (src, dst, msg_id).
 */
#define SEEN_CACHE_SIZE 10


/**
 * Identificadores lógicos de nodos dentro del mesh.
 *
 * No corresponden a direcciones BLE reales.
 * Son IDs de protocolo usados para:
 *  - Identificar el origen del mensaje
 *  - Decidir si el mensaje es para este nodo
 *  - Routing y depuración
 */
#define NODE_A 0x79C2
#define NODE_B 0x8FF9
#define NODE_C 0xCF18


/**
 * Company Identifier utilizado dentro del
 * Manufacturer Specific Data del advertising BLE.
 *
 * Solo los paquetes que contengan este COMPANY_ID
 * serán procesados por los nodos del mesh.
 *
 * Cualquier otro advertising BLE será ignorado.
 */
#define COMPANY_ID 0xBEEF


/**
 * Estructura base del paquete mesh.
 *
 * Representa la unidad mínima de información que se
 * transmite entre nodos a través de BLE advertising.
 *
 * El layout de este struct debe coincidir exactamente
 * con el payload enviado y recibido.
 */
struct MeshPacket {
    uint16_t src;     // Nodo origen (no cambia)
    uint16_t dst;     // Nodo destino lógico
    uint8_t  msg_id;  // ID único del mensaje (generado solo por el origen)
    uint8_t  ttl;     // Time To Live (saltos restantes)
    uint8_t  data;    // Payload de aplicación
};


/**
 * Entrada del cache de mensajes ya vistos.
 *
 * Se utiliza para detectar y descartar mensajes duplicados
 * recibidos por BLE advertising o por reenvíos.
 *
 * Un mensaje se identifica de forma única por:
 *   (src, dst, msg_id)
 *
 * El timestamp permite descartar entradas antiguas y
 * reutilizar msg_id sin conflictos.
 */
struct SeenMsg {
    uint16_t src;        // Nodo origen del mensaje
    uint16_t dst;        // Nodo destino del mensaje
    uint8_t  msg_id;     // ID del mensaje
    uint32_t timestamp;  // Tiempo (millis) en que se recibió
};

/** Declaración de las funciones a usar
*/
void init_node_id();
void scan_callback(ble_gap_evt_adv_report_t* report);
void start_scanning();
bool already_seen(uint16_t src, uint16_t dst, uint8_t msg_id);
void mark_seen(uint16_t src, uint16_t dst, uint8_t msg_id);
void forward_packet(MeshPacket& pkt);

/************************************************************
 *  Estado interno del nodo
 *
 *  Estas variables mantienen el estado de ejecución del
 *  nodo dentro del pseudomesh BLE.
 *
 *  Incluyen:
 *   - cache de mensajes vistos
 *   - identificación del nodo
 *   - contadores de envío
 *   - cola de reenvío de paquetes
 ************************************************************/

/**
 * Cache circular de mensajes ya procesados.
 *
 * Se utiliza para detectar mensajes duplicados y evitar
 * reprocesarlos o reenviarlos múltiples veces.
 *
 * Cada entrada representa un mensaje identificado por:
 *   (src, dst, msg_id)
 */
SeenMsg seen[SEEN_CACHE_SIZE];

/**
 * Índice circular del cache de mensajes vistos.
 *
 * Apunta a la próxima posición donde se sobrescribirá
 * una entrada antigua cuando el cache esté lleno.
 */
uint8_t seen_index = 0;


/**
 * Identificador lógico de este nodo dentro del mesh.
 *
 * Se asigna durante la inicialización según el rol
 * (Nodo A, B o C).
 */
uint16_t NODE_ID;


/**
 * Rol del nodo dentro del mesh.
 *
 * Valores típicos:
 *   0 = Nodo origen (envía mensajes)
 *   1 = Nodo router  (reenvía mensajes)
 *   2 = Nodo destino (consume mensajes)
 *
 * El rol determina el comportamiento del nodo en el loop.
 */
uint8_t my_node_role = 0;


/**
 * Contador de datos de aplicación.
 *
 * Se utiliza como payload de prueba para demostrar
 * el envío de mensajes entre nodos.
 *
 * Normalmente se incrementa en cada envío.
 */
uint8_t counter = 1;


/**
 * Identificador de mensaje local.
 *
 * Se incrementa por cada mensaje generado por este nodo.
 * Solo el nodo origen modifica este valor.
 *
 * Los routers y destinos nunca cambian msg_id.
 */
uint8_t msg_id = 0;


/**
 * Marca de tiempo del último envío de mensaje.
 *
 * Se usa para espaciar los envíos y evitar flooding
 * excesivo del advertising BLE.
 */
unsigned long lastSend = 0;


/************************************************************
 *  Cola de reenvío de paquetes (forwarding queue)
 ************************************************************/

/**
 * Tamaño máximo de la cola de paquetes pendientes
 * para reenviar.
 *
 * Permite desacoplar la recepción BLE del reenvío,
 * evitando reenviar dentro del callback de escaneo.
 */
#define QUEUE_SIZE 5


/**
 * Cola circular de paquetes pendientes de reenvío.
 *
 * Los routers insertan aquí los paquetes válidos
 * recibidos, y el loop principal los reenvía
 * de forma controlada.
 */
MeshPacket forward_queue[QUEUE_SIZE];


/**
 * Índice de lectura de la cola.
 *
 * Apunta al próximo paquete a reenviar.
 */
uint8_t queue_head = 0;


/**
 * Índice de escritura de la cola.
 *
 * Apunta a la próxima posición libre para insertar
 * un paquete recibido.
 */
uint8_t queue_tail = 0;


/**
 * Indica si la cola de reenvío está vacía.
 *
 * Simplifica la lógica de control sin necesidad
 * de comparar head y tail constantemente.
 */
bool queue_empty = true;

/*
 * setup()
 * ------
 * Inicializa el nodo BLE basado en RAK4631.
 *
 * - Configura el LED integrado como indicador de estado.
 * - Inicia la comunicación Serial (115200) y espera hasta 5 s
 *   a que se abra el monitor serie, parpadeando el LED.
 * - Genera e imprime el NODE_ID del dispositivo.
 * - Asigna el rol del nodo (A: iniciador, B: router, C: destino).
 * - Inicializa la pila BLE (Bluefruit) y ajusta la potencia TX.
 * - Inicia el escaneo BLE para el pseudomesh.
 */

void setup()
{
    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, HIGH);

    Serial.begin(115200);

    time_t timeout = millis();
    while (!Serial)
    {
        if ((millis() - timeout) < 5000)
        {
            delay(100);
            digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN));
        }
        else
        {
            break;
        }
    }

    Serial.println("================================");
    Serial.println("RAK4631 BLE pseudomesh example");
    Serial.println("================================");

    init_node_id();
    Serial.print("NODE ID generado: 0x");
    Serial.println(NODE_ID, HEX);
    
    if (NODE_ID == NODE_A) {
        my_node_role = 1;
        Serial.println("Soy NODO A (Iniciador)");
    } else if (NODE_ID == NODE_B) {
        my_node_role = 2;
        Serial.println("Soy NODO B (Router)");
    } else if (NODE_ID == NODE_C) {
        my_node_role = 3;
        Serial.println("Soy NODO C (Destino final)");
    } else {
        Serial.println("Nodo desconocido - Solo escucha");
    }

    Bluefruit.begin();
    Bluefruit.setTxPower(-40);

    // Todos los nodos escanean
    start_scanning();
    
    Serial.println("Nodo inicializado");
}

/*
 init_node_id()
 --------------
 Genera un identificador de nodo único usando el DEVICE ID
 interno del nRF52. Se combinan ambos registros mediante XOR
y se reduce a 16 bits para uso en el pseudomesh.
 */
void init_node_id()
{
    // Lee la primera mitad del identificador único del chip nRF52
    uint32_t id0 = NRF_FICR->DEVICEID[0];

    // Lee la segunda mitad del identificador único del chip nRF52
    uint32_t id1 = NRF_FICR->DEVICEID[1];

    // Combina ambos IDs usando XOR para mezclar la entropía
    // y limita el resultado a 16 bits para obtener un NODE_ID compacto
    NODE_ID = (id0 ^ id1) & 0xFFFF;
}



 /* start_scanning()
 ----------------
 Configura y arranca el escaneo BLE continuo.
 Todos los nodos escanean anuncios para detectar
 otros nodos del pseudomesh.
 */
void start_scanning()
{
    // Registra la función que se ejecutará cada vez que se reciba
    // un anuncio BLE durante el escaneo
    Bluefruit.Scanner.setRxCallback(scan_callback);

    // Reinicia automáticamente el escaneo si ocurre una desconexión BLE
    Bluefruit.Scanner.restartOnDisconnect(true);

    // Configura el escaneo BLE:
    // intervalo = 160 * 0.625 ms ≈ 100 ms
    // ventana   = 80  * 0.625 ms ≈ 50 ms
    Bluefruit.Scanner.setInterval(160, 80);

    // Desactiva el escaneo activo (no envía scan request)
    // Reduce consumo y evita interferencias innecesarias
    Bluefruit.Scanner.useActiveScan(false);

    // Inicia el escaneo BLE de forma indefinida (0 = sin tiempo límite)
    Bluefruit.Scanner.start(0);

    // Mensaje de depuración
    Serial.println(" Escaneando...");
}

/*
 * scan_callback()
 * ----------------
 * Callback de escaneo BLE invocado automáticamente por la pila Bluefruit
 * cada vez que se recibe un anuncio BLE.
 *
 * Flujo general:
 * 1. Extrae los Manufacturer Specific Data del anuncio.
 * 2. Filtra paquetes que no pertenecen a la red (Company ID).
 * 3. Descarta silenciosamente mensajes duplicados.
 * 4. Registra el mensaje como visto para evitar loops.
 * 5. Evita que el nodo origen reprocese sus propios mensajes.
 * 6. Si el nodo es el destino, consume el mensaje.
 * 7. Si no es destino y el TTL > 0, encola el mensaje para reenvío.
 *
 * Notas importantes:
 * - BLE puede entregar el mismo anuncio varias veces (RSSI distinto).
 * - El callback NO debe bloquear ni transmitir directamente.
 * - Siempre debe llamarse Bluefruit.Scanner.resume() antes de salir,
 *   o el escaneo BLE quedará detenido.
 *
 * @param report Puntero al reporte de advertising BLE recibido
 */

void scan_callback(ble_gap_evt_adv_report_t *report)
{
    uint8_t buffer[32];      // Buffer temporal para extraer el payload del anuncio BLE
    uint8_t len = 0;         // Longitud real de datos extraídos

    memset(buffer, 0, sizeof(buffer));

    // Extrae los Manufacturer Specific Data del anuncio BLE
    // y los copia en 'buffer'
    len = Bluefruit.Scanner.parseReportByType(
        report,
        BLE_GAP_AD_TYPE_MANUFACTURER_SPECIFIC_DATA,
        buffer,
        sizeof(buffer)
    );

    // Esperamos mínimo:
    // CID(2) + SRC(2) + DST(2) + MSG_ID(1) + TTL(1) + DATA(1)
    if (len < 9) {
        Bluefruit.Scanner.resume();  // Reanuda el escaneo inmediatamente
        return;
    }

    // Company ID en formato little-endian
    uint16_t cid = buffer[0] | (buffer[1] << 8);

    // Filtrar solo anuncios pertenecientes a nuestra red pseudomesh
    if (cid != COMPANY_ID) {
        Bluefruit.Scanner.resume();
        return;
    }

    // Parse del payload:
    // [CID_L][CID_H][SRC_H][SRC_L][DST_H][DST_L][MSG_ID][TTL][DATA]
    uint16_t src    = (buffer[2] << 8) | buffer[3];
    uint16_t dst    = (buffer[4] << 8) | buffer[5];
    uint8_t msg_id  = buffer[6];   // Identificador único del mensaje
    uint8_t ttl     = buffer[7];   // Saltos restantes permitidos
    uint8_t data    = buffer[8];   // Payload de aplicación


    // Evita reprocesar o reenviar mensajes ya vistos
    if (already_seen(src, dst, msg_id)) {
        Bluefruit.Scanner.resume();
        return;
    }

    // Registra el mensaje en el cache de mensajes vistos
    mark_seen(src, dst, msg_id);

    Serial.printf(
        "RX: 0x%04X→0x%04X | ID:%d TTL:%d Data:%d RSSI:%d\n",
        src, dst, msg_id, ttl, data, report->rssi
    );
    // Evitar que el nodo origen reenvíe sus propios mensajes
    if (src == NODE_ID) {
        Bluefruit.Scanner.resume();
        return;
    }
 
    // Si el mensaje es para este nodo, se consume
    if (dst == NODE_ID) {
        Serial.println("¡LLEGÓ A DESTINO!");
        digitalWrite(LED_BUILTIN, LOW);
        delay(100);
        digitalWrite(LED_BUILTIN, HIGH);
    }
    // Si no es destino y aún quedan saltos, se reenvía
    else if (ttl > 0) {
        Serial.printf(
            "Encolando para reenvío (TTL %d→%d)\n",
            ttl, ttl - 1
        );

        // Se crea una nueva copia del paquete con TTL decrementado
        MeshPacket pkt = {
            src,
            dst,
            msg_id,
            (uint8_t)(ttl - 1),
            data
        };

        // Inserción en cola circular si hay espacio disponible
        if (queue_empty || ((queue_head + 1) % QUEUE_SIZE) != queue_tail) {
            forward_queue[queue_head] = pkt;
            queue_head = (queue_head + 1) % QUEUE_SIZE;
            queue_empty = false;
        } else {
            Serial.println("Cola llena!");
        }
    }
    // TTL agotado: el mensaje muere aquí
    else {
        Serial.println("TTL agotado");
    }

    // Imprescindible: permite continuar recibiendo anuncios BLE
    Bluefruit.Scanner.resume();
}


/*
 * forward_packet()
 * ----------------
 * Transmite un paquete MeshPacket como anuncio BLE utilizando
 * Manufacturer Specific Data.
 *
 * - Construye el payload BLE con el formato del pseudomesh.
 * - Detiene temporalmente el escaneo para evitar conflictos RX/TX.
 * - Emite el paquete durante un corto periodo de tiempo.
 * - Reanuda el escaneo BLE al finalizar la transmisión.
 *
 * Nota:
 * BLE advertising no garantiza entrega; la redundancia se logra
 * mediante TTL y reenvíos por nodos intermedios.
 *
 * @param pkt Paquete a transmitir (ya con TTL decrementado)
 */

void forward_packet(MeshPacket& pkt)
{
    // Construcción del payload BLE (Manufacturer Specific Data)
    // Formato:
    // [CID_L][CID_H][SRC_H][SRC_L][DST_H][DST_L][MSG_ID][TTL][DATA]
    uint8_t payload[9] = {
        COMPANY_ID & 0xFF,
        COMPANY_ID >> 8,
        (uint8_t)(pkt.src >> 8),
        (uint8_t)(pkt.src & 0xFF),
        (uint8_t)(pkt.dst >> 8),
        (uint8_t)(pkt.dst & 0xFF),
        pkt.msg_id,
        pkt.ttl,
        pkt.data
    };
    
    // Pausar el escaneo para evitar colisiones RX/TX
    Bluefruit.Scanner.stop();
    delay(20);  // Tiempo de estabilización
    
    // Configuración del advertising BLE
    Bluefruit.Advertising.clearData();
    Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
    Bluefruit.Advertising.addManufacturerData(payload, sizeof(payload));

    // Intervalo de advertising:
    // 32 * 0.625 ms ≈ 20 ms (rápido para mejorar probabilidad de recepción)
    Bluefruit.Advertising.setInterval(32, 32);
    Bluefruit.Advertising.start(0);
    
    Serial.printf(
        "📡 TX: 0x%04X→0x%04X | ID:%d TTL:%d Data:%d\n", 
        pkt.src, pkt.dst, pkt.msg_id, pkt.ttl, pkt.data
    );

    digitalWrite(LED_BUILTIN, LOW);  // Indicador visual de TX
    
    // Ventana de transmisión (publica múltiples anuncios)
    delay(200);
    
    digitalWrite(LED_BUILTIN, HIGH);
    
    // Detener advertising
    Bluefruit.Advertising.stop();
    delay(20);  // Evita arranques inmediatos del escáner
    
    // Reanudar escaneo BLE
    Bluefruit.Scanner.start(0);
    
    Serial.println("TX completo");
}

/*
 * already_seen() / mark_seen()
 * ----------------------------
 * Implementan un cache circular de mensajes ya procesados
 * para evitar reprocesamiento y loops en el pseudomesh.
 *
 * Un mensaje se identifica de forma única por:
 *   (SRC, DST, MSG_ID)
 *
 * Las entradas expiran automáticamente tras un tiempo
 * determinado para permitir reutilización de IDs.
 */

bool already_seen(uint16_t src, uint16_t dst, uint8_t msg_id)
{
    uint32_t now = millis();     // Tiempo actual
    uint32_t timeout = 30000;    // Ventana de validez del cache (30 s)
    
    for (int i = 0; i < SEEN_CACHE_SIZE; i++)
    {
        // Coincidencia exacta de mensaje aún dentro del tiempo válido
        if (seen[i].src == src && 
            seen[i].dst == dst && 
            seen[i].msg_id == msg_id &&
            (now - seen[i].timestamp) < timeout)
        {
            return true;         // Mensaje duplicado
        }
    }
    return false;                // Mensaje nuevo
}


void mark_seen(uint16_t src, uint16_t dst, uint8_t msg_id)
{
    // Inserción en cache circular (sobrescribe entradas antiguas)
    seen[seen_index].src = src;
    seen[seen_index].dst = dst;
    seen[seen_index].msg_id = msg_id;
    seen[seen_index].timestamp = millis();
    
    // Avanza índice circular
    seen_index = (seen_index + 1) % SEEN_CACHE_SIZE;
}


/*
 * loop()
 * ------
 * Bucle principal del pseudomesh.
 *
 * - El Nodo A genera y envía paquetes periódicamente.
 * - Todos los nodos procesan la cola de reenvíos pendiente.
 * - La transmisión se realiza fuera del callback BLE
 *   para evitar bloqueos y conflictos RX/TX.
 *
 * El loop actúa como un scheduler simple y cooperativo.
 */

void loop()
{
    // Nodo A: generación de paquetes iniciales
    if (my_node_role == 1)
    {
        // Envío periódico cada 5 segundos
        if (millis() - lastSend >= 5000)
        {
            lastSend = millis();
            
            // Límite de mensajes para pruebas
            if (counter <= 20)
            {
                MeshPacket pkt;
                pkt.src = NODE_A;          // Nodo origen fijo
                pkt.dst = NODE_C;          // Destino final
                pkt.msg_id = msg_id++;     // ID incremental del mensaje
                pkt.ttl = 4;               // Saltos máximos permitidos
                pkt.data = counter++;      // Payload de aplicación
                
                Serial.println("════════════════════════════════");
                Serial.printf(
                    "ENVIANDO: ID:%d Data:%d → 0x%04X\n", 
                    pkt.msg_id, pkt.data, pkt.dst
                );
                
                // Transmisión como advertising BLE
                forward_packet(pkt);
            }
        }
    }
    
    // Procesamiento de la cola de reenvíos (routers y nodos intermedios)
    if (!queue_empty)
    {
        // Extrae el siguiente paquete de la cola circular
        MeshPacket pkt = forward_queue[queue_tail];
        queue_tail = (queue_tail + 1) % QUEUE_SIZE;
        
        // Detecta si la cola queda vacía tras extraer
        if (queue_tail == queue_head) {
            queue_empty = true;
        }
        
        // Reenvío del paquete
        forward_packet(pkt);
        
        // Espaciado entre reenvíos para evitar saturar el canal BLE
        delay(100);
    }
    
    // Pequeña pausa para ceder tiempo a la pila BLE
    delay(10);
}
