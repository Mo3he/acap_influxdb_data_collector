#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <glib.h>
#include <glib-unix.h>
#include <signal.h>
#include <stdarg.h>
#include <time.h>
#include <sys/statvfs.h>
#include <fcntl.h>
#include <unistd.h>
#include <curl/curl.h>

#include "ACAP.h"
#include "cJSON.h"
#include "influxdb.h"

#define APP_PACKAGE "acap_influxdb"

#define LOG(fmt, args...)      { syslog(LOG_INFO, fmt, ## args); printf(fmt, ## args); }
#define LOG_WARN(fmt, args...) { syslog(LOG_WARNING, fmt, ## args); printf(fmt, ## args); }

static InfluxDB_Config influxdb_config;
static GMainLoop *main_loop = NULL;
static guint collect_timer_id = 0;

static gboolean collect_and_send(gpointer user_data);
static void collector_problem(const char* fmt, ...) G_GNUC_PRINTF(1, 2);

/*-----------------------------------------------------
 * Data collectors — system
 *-----------------------------------------------------*/

/* Share of CPU time, all cores, spent busy since the previous call; -1 on
 * the first call (no interval yet). */
static double get_cpu_usage_percent(void) {
    static unsigned long long prev_total = 0, prev_idle = 0;
    unsigned long long v[8] = {0};
    char line[512] = "";
    FILE* f = fopen("/proc/stat", "r");
    if (!f) return -1.0;
    char* got = fgets(line, sizeof(line), f);
    fclose(f);
    if (!got) return -1.0;
    int n = sscanf(line, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                   &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
    if (n < 4) return -1.0;

    unsigned long long total = 0;
    for (int i = 0; i < 8; i++)
        total += v[i];
    unsigned long long idle = v[3] + v[4]; /* idle + iowait */
    unsigned long long d_total = total - prev_total, d_idle = idle - prev_idle;
    int first = prev_total == 0;
    prev_total = total;
    prev_idle  = idle;
    if (first || d_total == 0 || d_idle > d_total) return -1.0;
    return 100.0 * (double)(d_total - d_idle) / (double)d_total;
}

static double get_memory_usage_percent(void) {
    FILE* f = fopen("/proc/meminfo", "r");
    if (!f) return -1.0;

    long mem_total = 0, mem_available = 0;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        long val;
        if (sscanf(line, "MemTotal: %ld kB", &val) == 1)      mem_total     = val;
        if (sscanf(line, "MemAvailable: %ld kB", &val) == 1)  mem_available = val;
        if (mem_total && mem_available) break;
    }
    fclose(f);
    if (mem_total <= 0) return -1.0;
    return (double)(mem_total - mem_available) / (double)mem_total * 100.0;
}

/* The SoC's thermal zone; where the app may not read it (AXIS OS 13), the
 * device's first temperature sensor (temperaturecontrol.cgi). */
static double get_temperature(void) {
    int fd = open("/sys/class/thermal/thermal_zone0/temp", O_RDONLY);
    if (fd >= 0) {
        char buf[32] = {0};
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        int millideg = 0;
        if (n > 0 && sscanf(buf, "%d", &millideg) == 1)
            return (double)millideg / 1000.0;
    }

    /* Not asked again once it fails: a device without the API (the P7304
     * encoder) would log a 404 on every poll. */
    static int no_sensor = 0;
    if (no_sensor) return -999.0;
    char* body = ACAP_VAPIX_Get("temperaturecontrol.cgi");
    double celsius = -999.0;
    const char* found = body ? strstr(body, "Sensor.S0.Celsius=") : NULL;
    if (found)
        sscanf(found + strlen("Sensor.S0.Celsius="), "%lf", &celsius);
    else
        no_sensor = 1;
    free(body);
    return celsius;
}

static double get_storage_usage_percent(void) {
    struct statvfs st;
    const char* paths[] = {
        "/var/spool/storage/SD_DISK",
        "/mnt/SD_DISK",
        "/sdcard",
        NULL
    };
    for (int i = 0; paths[i]; i++) {
        if (statvfs(paths[i], &st) == 0 && st.f_blocks > 0) {
            return (double)(st.f_blocks - st.f_bfree) / (double)st.f_blocks * 100.0;
        }
    }
    return -1.0;
}

/*-----------------------------------------------------
 * Data collectors — VAPIX (write their own points, one per zone/channel)
 *-----------------------------------------------------*/

static void collect_thermometry(GString* batch, const char* serial) {
    const char* body = "{\"apiVersion\":\"1.0\",\"method\":\"getAreaStatus\"}";
    char* resp = ACAP_VAPIX_Post("thermometry.cgi", body);
    if (!resp) return;

    cJSON* json = cJSON_Parse(resp);
    free(resp);
    if (!json) return;

    cJSON* data     = cJSON_GetObjectItem(json, "data");
    cJSON* areaList = data ? cJSON_GetObjectItem(data, "areaList") : NULL;

    if (areaList && cJSON_IsArray(areaList)) {
        int idx = 0;
        cJSON* area;
        cJSON_ArrayForEach(area, areaList) {
            InfluxDB_Point* pt = InfluxDB_Point_Create("thermal_zones");
            if (!pt) { idx++; continue; }

            if (serial) InfluxDB_Point_Add_Tag(pt, "serial", serial);

            cJSON* name_item = cJSON_GetObjectItem(area, "name");
            cJSON* id_item   = cJSON_GetObjectItem(area, "id");
            char zone_tag[64];
            if (name_item && name_item->valuestring && name_item->valuestring[0])
                snprintf(zone_tag, sizeof(zone_tag), "%s", name_item->valuestring);
            else if (id_item)
                snprintf(zone_tag, sizeof(zone_tag), "%d", (int)id_item->valuedouble);
            else
                snprintf(zone_tag, sizeof(zone_tag), "%d", idx);
            InfluxDB_Point_Add_Tag(pt, "zone", zone_tag);

            /* Support both field naming conventions from different camera/zone types */
            cJSON* f_avg = cJSON_GetObjectItem(area, "averageTemperature");
            if (!f_avg) f_avg = cJSON_GetObjectItem(area, "avg");
            cJSON* f_max = cJSON_GetObjectItem(area, "maxTemperature");
            if (!f_max) f_max = cJSON_GetObjectItem(area, "max");
            cJSON* f_min = cJSON_GetObjectItem(area, "minTemperature");
            if (!f_min) f_min = cJSON_GetObjectItem(area, "min");
            cJSON* f_trig = cJSON_GetObjectItem(area, "triggered");

            if (f_avg)  InfluxDB_Point_Add_Field_Float(pt, "avg_c",     f_avg->valuedouble);
            if (f_max)  InfluxDB_Point_Add_Field_Float(pt, "max_c",     f_max->valuedouble);
            if (f_min)  InfluxDB_Point_Add_Field_Float(pt, "min_c",     f_min->valuedouble);
            if (f_trig) InfluxDB_Point_Add_Field_Bool(pt,  "triggered",
                            cJSON_IsTrue(f_trig) ? 1 : 0);

            InfluxDB_Point_Append(batch, pt);
            InfluxDB_Point_Free(pt);
            idx++;
        }
    }
    cJSON_Delete(json);
}


static void collect_spot_temperature(GString* batch, const char* serial) {
    const char* body =
        "{\"apiVersion\":\"1.3\",\"method\":\"getSpotTemperature\","
        "\"params\":{\"coordinateSystem\":\"coord_neg1_1\",\"imagesource\":0}}";
    char* resp = ACAP_VAPIX_Post("thermometry.cgi", body);
    if (!resp) return;

    cJSON* json = cJSON_Parse(resp);
    free(resp);
    if (!json) return;

    cJSON* data     = cJSON_GetObjectItem(json, "data");
    cJSON* f_temp = data ? cJSON_GetObjectItem(data, "spotTemperature") : NULL;

    if (f_temp) {
        InfluxDB_Point* pt = InfluxDB_Point_Create("thermal_spot");
        if (pt) {
            if (serial) InfluxDB_Point_Add_Tag(pt, "serial", serial);
            InfluxDB_Point_Add_Field_Float(pt, "temperature_c", f_temp->valuedouble);
            InfluxDB_Point_Append(batch, pt);
            InfluxDB_Point_Free(pt);
        }
    }
    cJSON_Delete(json);
}


/*-----------------------------------------------------
 * Data collector — P8815-2 3D people counter
 *-----------------------------------------------------*/

static void collect_people_counter(GString* batch, const char* serial) {
    char* resp = ACAP_VAPIX_Get_Path("/a3dpc/api/occupancy");
    if (!resp) return;

    cJSON* json = cJSON_Parse(resp);
    free(resp);
    if (!json) return;

    cJSON* f_occupancy = cJSON_GetObjectItem(json, "occupancy");
    cJSON* f_in        = cJSON_GetObjectItem(json, "total_in");
    cJSON* f_out       = cJSON_GetObjectItem(json, "total_out");

    if (f_occupancy || f_in || f_out) {
        InfluxDB_Point* pt = InfluxDB_Point_Create("people_counter");
        if (pt) {
            if (serial) InfluxDB_Point_Add_Tag(pt, "serial", serial);
            if (f_occupancy) InfluxDB_Point_Add_Field_Float(pt, "occupancy",  f_occupancy->valuedouble);
            if (f_in)        InfluxDB_Point_Add_Field_Float(pt, "total_in",   f_in->valuedouble);
            if (f_out)       InfluxDB_Point_Add_Field_Float(pt, "total_out",  f_out->valuedouble);
            InfluxDB_Point_Append(batch, pt);
            InfluxDB_Point_Free(pt);
        }
    }
    cJSON_Delete(json);
}

/*-----------------------------------------------------
 * Data collector — AXIS D6310 air quality sensor
 *-----------------------------------------------------*/

static const struct { const char* category; const char* field; } AQ_METRICS[] = {
    { "TEMPERATURE", "Temperature"  },
    { "HUMIDITY",    "Humidity"   },
    { "CO2",         "CO2"        },
    { "VOC",         "VOC"      },
    { "NOX",         "NOX"      },
    { "AQI",         "AQI"            },
    { "PM1_0",       "PM1_0"     },
    { "PM2_5",       "PM2_5"     },
    { "PM4_0",       "PM4_0"     },
    { "PM10_0",      "PM10_0"    },
    { NULL, NULL }
};

static void collect_air_quality(GString* batch, const char* serial) {
    char* sensors_resp = ACAP_VAPIX_Get_Path("/config/rest/airqualitymonitor/v1beta/sensors");
    if (!sensors_resp) return;

    cJSON* sensors_root = cJSON_Parse(sensors_resp);
    free(sensors_resp);
    if (!sensors_root) {
        collector_problem("Air quality: sensor list unreadable");
        return;
    }

    /* Response: {"status":"success","data":[...]} */
    cJSON* data_field = cJSON_GetObjectItem(sensors_root, "data");
    cJSON* sensors = cJSON_IsArray(data_field) ? data_field
                   : cJSON_IsArray(sensors_root) ? sensors_root
                   : NULL;
    if (!sensors) {
        collector_problem("Air quality: no sensor list (is this an air quality sensor?)");
        cJSON_Delete(sensors_root);
        return;
    }

    cJSON* sensor;
    cJSON_ArrayForEach(sensor, sensors) {
        cJSON* id_item   = cJSON_GetObjectItem(sensor, "sensorId");
        cJSON* connected = cJSON_GetObjectItem(sensor, "connected");
        if (!id_item || !id_item->valuestring || !cJSON_IsTrue(connected))
            continue;

        const char* sensor_id = id_item->valuestring;
        InfluxDB_Point* pt = InfluxDB_Point_Create("air_quality");
        if (!pt) continue;

        if (serial)    InfluxDB_Point_Add_Tag(pt, "serial",    serial);
        InfluxDB_Point_Add_Tag(pt, "sensor_id", sensor_id);

        int has_fields = 0;

        long long now_s   = (long long)time(NULL);
        long long start_s = now_s - 120;

        for (int i = 0; AQ_METRICS[i].category; i++) {
            char path[256];
            snprintf(path, sizeof(path),
                "/config/rest/airqualitymonitor/v1beta/sensors/%s/getHistoryData",
                sensor_id);

            /* Body must be wrapped in "data": {...} and timestamps are Unix seconds */
            char body[256];
            snprintf(body, sizeof(body),
                "{\"data\":{\"category\":\"%s\",\"startTime\":%lld,\"endTime\":%lld}}",
                AQ_METRICS[i].category, start_s, now_s);

            char* resp = ACAP_VAPIX_Post_Path(path, body);
            if (!resp) {
                collector_problem("Air quality: no answer for %s", AQ_METRICS[i].category);
                continue;
            }

            cJSON* json = cJSON_Parse(resp);
            if (!json) {
                collector_problem("Air quality: invalid answer for %s", AQ_METRICS[i].category);
                free(resp);
                continue;
            }
            free(resp);

            cJSON* status = cJSON_GetObjectItem(json, "status");
            if (status && status->valuestring &&
                strcmp(status->valuestring, "success") == 0) {
                cJSON* data         = cJSON_GetObjectItem(json, "data");
                cJSON* measurements = data ? cJSON_GetObjectItem(data, "measurement") : NULL;
                if (measurements && cJSON_IsArray(measurements)) {
                    int count = cJSON_GetArraySize(measurements);
                    if (count > 0) {
                        cJSON* last = cJSON_GetArrayItem(measurements, count - 1);
                        if (last) {
                            InfluxDB_Point_Add_Field_Float(pt, AQ_METRICS[i].field,
                                                           last->valuedouble);
                            has_fields = 1;
                        }
                    }
                }
            } else {
                cJSON* err = cJSON_GetObjectItem(json, "error");
                cJSON* msg = err ? cJSON_GetObjectItem(err, "message") : NULL;
                collector_problem("Air quality: %s: %s", AQ_METRICS[i].category,
                         msg && msg->valuestring ? msg->valuestring : "unknown");
            }
            cJSON_Delete(json);
        }

        if (has_fields) {
            InfluxDB_Point_Append(batch, pt);
        }
        InfluxDB_Point_Free(pt);
    }
    cJSON_Delete(sensors_root);
}


/*-----------------------------------------------------
 * Config
 *
 * Settings arrive on the HTTP thread; the poll runs in the main loop. Both
 * go through cfg_lock, and the poll works on its own copy.
 *-----------------------------------------------------*/

static GMutex cfg_lock;
static cJSON* selected_types = NULL;

static gboolean apply_poll_interval(gpointer data) {
    int interval = GPOINTER_TO_INT(data);
    if (interval < 10) interval = 10;
    if (collect_timer_id)
        g_source_remove(collect_timer_id);
    collect_timer_id = g_timeout_add_seconds(interval, collect_and_send, NULL);
    return G_SOURCE_REMOVE;
}

static void apply_influxdb_config(cJSON* influx) {
    const char* url    = cJSON_GetStringValue(cJSON_GetObjectItem(influx, "url"));
    const char* org    = cJSON_GetStringValue(cJSON_GetObjectItem(influx, "org"));
    const char* bucket = cJSON_GetStringValue(cJSON_GetObjectItem(influx, "bucket"));
    const char* token  = cJSON_GetStringValue(cJSON_GetObjectItem(influx, "token"));
    InfluxDB_Config next = {
        .url = (char*)url, .org = (char*)org, .bucket = (char*)bucket, .token = (char*)token,
        .enabled = cJSON_IsTrue(cJSON_GetObjectItem(influx, "enabled")),
    };

    g_mutex_lock(&cfg_lock);
    InfluxDB_Config_Free(&influxdb_config);
    InfluxDB_Config_Copy(&influxdb_config, &next);
    g_mutex_unlock(&cfg_lock);

    ACAP_STATUS_SetString("influxdb", "state", next.enabled ? "waiting" : "disabled");
    ACAP_STATUS_SetString("influxdb", "lastError", "");
}

static void Settings_Updated_Callback(const char* service, cJSON* data) {
    if (!data) return;
    if (strcmp(service, "influxdb") == 0) {
        apply_influxdb_config(data);
    } else if (strcmp(service, "dataCollection") == 0) {
        cJSON* types = cJSON_GetObjectItem(data, "selectedDataTypes");
        g_mutex_lock(&cfg_lock);
        cJSON_Delete(selected_types);
        selected_types = cJSON_IsObject(types) ? cJSON_Duplicate(types, 1) : NULL;
        g_mutex_unlock(&cfg_lock);
        cJSON* item = cJSON_GetObjectItem(data, "pollIntervalSeconds");
        int interval = cJSON_IsNumber(item) ? (int)item->valuedouble : 30;
        g_idle_add(apply_poll_interval, GINT_TO_POINTER(interval));
    }
}

/*-----------------------------------------------------
 * Write results: logged and fired as an event only when they change, so a
 * server that stays down does not flood the log.
 *-----------------------------------------------------*/

static char last_error[256] = "";
static double points_written = 0;

static void report_write(int ok, int points, const char* err) {
    char now[32];
    time_t t = time(NULL);
    strftime(now, sizeof(now), "%Y-%m-%dT%H:%M:%SZ", gmtime(&t));
    if (ok) {
        points_written += points;
        ACAP_STATUS_SetString("influxdb", "state", "ok");
        ACAP_STATUS_SetString("influxdb", "lastWrite", now);
        ACAP_STATUS_SetString("influxdb", "lastError", "");
        ACAP_STATUS_SetNumber("influxdb", "pointsWritten", points_written);
        if (last_error[0]) {
            LOG("InfluxDB: writing again\n");
            ACAP_EVENTS_Fire_State("writeError", 0);
            last_error[0] = '\0';
        }
        return;
    }
    ACAP_STATUS_SetString("influxdb", "state", "error");
    ACAP_STATUS_SetString("influxdb", "lastError", err);
    ACAP_STATUS_SetString("influxdb", "lastErrorTime", now);
    if (strcmp(err, last_error) != 0) {
        LOG_WARN("InfluxDB: write failed: %s\n", err);
        if (!last_error[0])
            ACAP_EVENTS_Fire_State("writeError", 1);
        snprintf(last_error, sizeof(last_error), "%s", err);
    }
}

/* A data source that cannot be read (e.g. a type selected on a device that
 * lacks it): logged when the problem changes, always shown in the status. */
static char last_problem[256] = "";
static void collector_problem(const char* fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    ACAP_STATUS_SetString("collector", "lastProblem", msg);
    if (strcmp(msg, last_problem) != 0) {
        LOG_WARN("%s\n", msg);
        snprintf(last_problem, sizeof(last_problem), "%s", msg);
    }
}

/*-----------------------------------------------------
 * Periodic data collection
 *-----------------------------------------------------*/

static int selected(cJSON* types, const char* name) {
    return cJSON_IsTrue(cJSON_GetObjectItem(types, name));
}

static gboolean collect_and_send(gpointer user_data) {
    InfluxDB_Config config;
    g_mutex_lock(&cfg_lock);
    if (!influxdb_config.enabled) {
        g_mutex_unlock(&cfg_lock);
        return G_SOURCE_CONTINUE;
    }
    InfluxDB_Config_Copy(&config, &influxdb_config);
    /* No selection saved yet: the basic system metrics */
    cJSON* types = selected_types ? cJSON_Duplicate(selected_types, 1) : NULL;
    g_mutex_unlock(&cfg_lock);

    const char* serial = ACAP_DEVICE_Prop("serial");
    GString* batch = g_string_new(NULL);
    int points = 0;

    InfluxDB_Point* point = InfluxDB_Point_Create("device_metrics");
    if (point) {
        if (serial) InfluxDB_Point_Add_Tag(point, "serial", serial);
        if (!types || selected(types, "cpu")) {
            double cpu = get_cpu_usage_percent();
            if (cpu >= 0.0)
                InfluxDB_Point_Add_Field_Float(point, "cpu_usage_pct", cpu);
            InfluxDB_Point_Add_Field_Float(point, "load_average_15m", ACAP_DEVICE_CPU_Average());
        }
        if (!types || selected(types, "memory")) {
            double mem = get_memory_usage_percent();
            if (mem >= 0.0)
                InfluxDB_Point_Add_Field_Float(point, "memory_usage_pct", mem);
        }
        if (!types || selected(types, "network"))
            InfluxDB_Point_Add_Field_Float(point, "network_kbps", ACAP_DEVICE_Network_Average());
        if (!types || selected(types, "temperature")) {
            double temp = get_temperature();
            if (temp > -999.0)
                InfluxDB_Point_Add_Field_Float(point, "temperature_c", temp);
        }
        if (selected(types, "uptime"))
            InfluxDB_Point_Add_Field_Float(point, "uptime_seconds", ACAP_DEVICE_Uptime());
        if (selected(types, "storage")) {
            double storage = get_storage_usage_percent();
            if (storage >= 0.0)
                InfluxDB_Point_Add_Field_Float(point, "storage_usage_pct", storage);
        }
        if (point->fields->child)
            points += InfluxDB_Point_Append(batch, point);
        InfluxDB_Point_Free(point);
    }

    gsize before = batch->len;
    if (selected(types, "thermometry"))
        collect_thermometry(batch, serial);
    if (selected(types, "spot_temperature"))
        collect_spot_temperature(batch, serial);
    if (selected(types, "air_quality"))
        collect_air_quality(batch, serial);
    if (selected(types, "people_counter"))
        collect_people_counter(batch, serial);
    for (gsize i = before; i < batch->len; i++)
        points += batch->str[i] == '\n';

    if (points > 0) {
        char err[256];
        int ok = InfluxDB_Post(&config, batch->str, err, sizeof(err));
        report_write(ok, points, err);
    }

    g_string_free(batch, TRUE);
    cJSON_Delete(types);
    InfluxDB_Config_Free(&config);
    return G_SOURCE_CONTINUE;
}


/*-----------------------------------------------------
 * Debug endpoint — exposes raw D6310 API responses
 *-----------------------------------------------------*/

static void debug_add_post(cJSON* out, const char* key,
                           const char* path, const char* body) {
    long http_code = 0;
    char* resp = ACAP_VAPIX_Post_Path_Raw(path, body, &http_code);

    char code_key[128];
    snprintf(code_key, sizeof(code_key), "%s_http", key);
    cJSON_AddNumberToObject(out, code_key, (double)http_code);
    cJSON_AddStringToObject(out, key, resp ? resp : "(null — curl error)");
    if (resp) {
        char parsed_key[128];
        snprintf(parsed_key, sizeof(parsed_key), "%s_parsed", key);
        cJSON* p = cJSON_Parse(resp);
        cJSON_AddItemToObject(out, parsed_key, p ? p : cJSON_CreateNull());
        free(resp);
    }
}

static void HTTP_Debug_AirQuality(const ACAP_HTTP_Response response,
                                  const ACAP_HTTP_Request  request) {
    cJSON* out = cJSON_CreateObject();

    char* sensors_resp = ACAP_VAPIX_Get_Path(
        "/config/rest/airqualitymonitor/v1beta/sensors");
    cJSON_AddStringToObject(out, "sensors_raw",
        sensors_resp ? sensors_resp : "NULL");
    if (sensors_resp) {
        cJSON* p = cJSON_Parse(sensors_resp);
        cJSON_AddItemToObject(out, "sensors_parsed", p ? p : cJSON_CreateNull());
        free(sensors_resp);
    }

    char* s0 = ACAP_VAPIX_Get_Path(
        "/config/rest/airqualitymonitor/v1beta/sensors/0");
    cJSON_AddStringToObject(out, "sensor0_get", s0 ? s0 : "NULL");
    if (s0) { cJSON_AddItemToObject(out, "sensor0_get_parsed",
        cJSON_Parse(s0) ?: cJSON_CreateNull()); free(s0); }

    long long now_s   = (long long)time(NULL);
    long long start_s = now_s - 120;
    const char* hist_path =
        "/config/rest/airqualitymonitor/v1beta/sensors/0/getHistoryData";

    char co2_body[256];
    snprintf(co2_body, sizeof(co2_body),
        "{\"data\":{\"category\":\"CO2\",\"startTime\":%lld,\"endTime\":%lld}}",
        start_s, now_s);
    debug_add_post(out, "historyData_CO2", hist_path, co2_body);

    char temp_body[256];
    snprintf(temp_body, sizeof(temp_body),
        "{\"data\":{\"category\":\"TEMPERATURE\",\"startTime\":%lld,\"endTime\":%lld}}",
        start_s, now_s);
    debug_add_post(out, "historyData_TEMPERATURE", hist_path, temp_body);

    ACAP_HTTP_Respond_JSON(response, out);
    cJSON_Delete(out);
}

/*-----------------------------------------------------
 * Test connection endpoint
 *
 * GET checks the saved settings; POST checks {url, org, bucket, token} as
 * typed on the settings page, before they are saved. An empty write is
 * accepted only when all four are right, and needs only write permission.
 * An empty token means the saved one, which is only sent to the saved URL.
 *-----------------------------------------------------*/

static void HTTP_Test_Connection(const ACAP_HTTP_Response response, const ACAP_HTTP_Request request) {
    InfluxDB_Config config;
    const char* method = ACAP_HTTP_Get_Method(request);
    cJSON* body = NULL;
    if (method && strcmp(method, "POST") == 0) {
        /* Forms on other websites can't send JSON. */
        const char* type = ACAP_HTTP_Get_Content_Type(request);
        if (!type || strcmp(type, "application/json") != 0) {
            ACAP_HTTP_Respond_Error(response, 415, "Unsupported Media Type - Use application/json");
            return;
        }
        const char* text = ACAP_HTTP_Get_Body(request);
        body = text ? cJSON_Parse(text) : NULL;
        if (!cJSON_IsObject(body)) {
            cJSON_Delete(body);
            ACAP_HTTP_Respond_Error(response, 400, "Expected JSON with url, org, bucket and token");
            return;
        }
        InfluxDB_Config typed = {
            .url    = cJSON_GetStringValue(cJSON_GetObjectItem(body, "url")),
            .org    = cJSON_GetStringValue(cJSON_GetObjectItem(body, "org")),
            .bucket = cJSON_GetStringValue(cJSON_GetObjectItem(body, "bucket")),
            .token  = cJSON_GetStringValue(cJSON_GetObjectItem(body, "token")),
        };
        g_mutex_lock(&cfg_lock);
        if ((!typed.token || !*typed.token) && typed.url && influxdb_config.url && strcmp(typed.url, influxdb_config.url) == 0)
            typed.token = influxdb_config.token;
        InfluxDB_Config_Copy(&config, &typed);
        g_mutex_unlock(&cfg_lock);
        cJSON_Delete(body);
    } else {
        g_mutex_lock(&cfg_lock);
        InfluxDB_Config_Copy(&config, &influxdb_config);
        g_mutex_unlock(&cfg_lock);
    }

    char err[256];
    int ok = InfluxDB_Post(&config, "", err, sizeof(err));
    InfluxDB_Config_Free(&config);
    if (ok)
        ACAP_HTTP_Respond_Text(response, "OK");
    else
        ACAP_HTTP_Respond_Error(response, 502, err);
}


/*-----------------------------------------------------
 * Signal handler & main
 *-----------------------------------------------------*/

static gboolean signal_handler(gpointer user_data) {
    LOG("Received SIGTERM, shutting down\n");
    if (main_loop && g_main_loop_is_running(main_loop))
        g_main_loop_quit(main_loop);
    return G_SOURCE_REMOVE;
}

int main(void) {
    openlog(APP_PACKAGE, LOG_PID | LOG_CONS, LOG_USER);
    LOG("------ Starting %s ------\n", APP_PACKAGE);

    /* First, before a library installs GLib's signal handler: a stop that arrives
     * while the app starts (AXIS OS restarts it right after an install) waits for
     * the main loop. Added later, it was lost, and AXIS OS killed the app after 90 s. */
    main_loop = g_main_loop_new(NULL, FALSE);
    GSource* sig = g_unix_signal_source_new(SIGTERM);
    if (sig) {
        g_source_set_callback(sig, signal_handler, NULL, NULL);
        g_source_attach(sig, NULL);
    }

    curl_global_init(CURL_GLOBAL_DEFAULT);

    memset(&influxdb_config, 0, sizeof(InfluxDB_Config));
    ACAP_STATUS_SetString("influxdb", "state", "disabled");
    get_cpu_usage_percent(); /* first sample, so the first poll has a value */

    /* Calls Settings_Updated_Callback for every saved setting */
    cJSON* settings = ACAP_Init(APP_PACKAGE, Settings_Updated_Callback);
    if (!settings) {
        LOG_WARN("ACAP_Init failed\n");
        return EXIT_FAILURE;
    }

    ACAP_STATUS_SetString("app", "status", "Running");
    ACAP_HTTP_Node("test", HTTP_Test_Connection);
    ACAP_HTTP_Node("debug", HTTP_Debug_AirQuality);
    if (!collect_timer_id)
        apply_poll_interval(GINT_TO_POINTER(30));

    g_main_loop_run(main_loop);

    LOG("Cleaning up %s\n", APP_PACKAGE);
    ACAP_Cleanup();
    InfluxDB_Config_Free(&influxdb_config);
    cJSON_Delete(selected_types);
    curl_global_cleanup();
    closelog();
    return EXIT_SUCCESS;
}
