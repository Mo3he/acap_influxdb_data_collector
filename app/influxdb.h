#ifndef INFLUXDB_H
#define INFLUXDB_H

#include <glib.h>
#include "cJSON.h"

typedef struct {
    char* url;
    char* org;
    char* bucket;
    char* token;
    int enabled;
} InfluxDB_Config;

typedef struct {
    char* measurement;
    cJSON* tags;
    cJSON* fields;
    long long timestamp;
} InfluxDB_Point;

InfluxDB_Point* InfluxDB_Point_Create(const char* measurement);
void InfluxDB_Point_Add_Tag(InfluxDB_Point* point, const char* key, const char* value);
void InfluxDB_Point_Add_Field_Int(InfluxDB_Point* point, const char* key, int value);
void InfluxDB_Point_Add_Field_Float(InfluxDB_Point* point, const char* key, double value);
void InfluxDB_Point_Add_Field_Bool(InfluxDB_Point* point, const char* key, int value);
void InfluxDB_Point_Add_Field_String(InfluxDB_Point* point, const char* key, const char* value);
/* Appends the point as one line-protocol line; returns 0 when it has no valid field. */
int InfluxDB_Point_Append(GString* batch, const InfluxDB_Point* point);
void InfluxDB_Point_Free(InfluxDB_Point* point);

/* POSTs a batch of lines to /api/v2/write. An empty body writes nothing but
 * still checks the URL, organization, bucket and token. Returns 1 on success;
 * otherwise 0 with the reason in err. */
int InfluxDB_Post(const InfluxDB_Config* config, const char* body, char* err, size_t err_size);

void InfluxDB_Config_Copy(InfluxDB_Config* dst, const InfluxDB_Config* src);
void InfluxDB_Config_Free(InfluxDB_Config* config);

#endif
