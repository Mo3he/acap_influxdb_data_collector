#include "influxdb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <curl/curl.h>

/* Line-protocol escaping: measurement names escape ',' and ' '; tag keys,
 * tag values and field keys also '='; string field values '"' and '\'. */
static void lp_append(GString* out, const char* s, const char* specials) {
    for (; s && *s; s++) {
        if (strchr(specials, *s))
            g_string_append_c(out, '\\');
        g_string_append_c(out, *s);
    }
}

InfluxDB_Point* InfluxDB_Point_Create(const char* measurement) {
    InfluxDB_Point* point = malloc(sizeof(InfluxDB_Point));
    if (!point) return NULL;

    point->measurement = strdup(measurement);
    point->tags        = cJSON_CreateObject();
    point->fields      = cJSON_CreateObject();
    point->timestamp   = (long long)time(NULL) * 1000000000LL;

    return point;
}

void InfluxDB_Point_Add_Tag(InfluxDB_Point* point, const char* key, const char* value) {
    if (!point || !point->tags || !value || !*value) return;
    cJSON_AddStringToObject(point->tags, key, value);
}

void InfluxDB_Point_Add_Field_Int(InfluxDB_Point* point, const char* key, int value) {
    if (!point || !point->fields) return;
    cJSON_AddNumberToObject(point->fields, key, (double)value);
}

void InfluxDB_Point_Add_Field_Float(InfluxDB_Point* point, const char* key, double value) {
    if (!point || !point->fields) return;
    cJSON_AddNumberToObject(point->fields, key, value);
}

void InfluxDB_Point_Add_Field_Bool(InfluxDB_Point* point, const char* key, int value) {
    if (!point || !point->fields) return;
    cJSON_AddBoolToObject(point->fields, key, value ? 1 : 0);
}

void InfluxDB_Point_Add_Field_String(InfluxDB_Point* point, const char* key, const char* value) {
    if (!point || !point->fields) return;
    cJSON_AddStringToObject(point->fields, key, value);
}

int InfluxDB_Point_Append(GString* batch, const InfluxDB_Point* point) {
    if (!batch || !point || !point->fields) return 0;

    GString* line = g_string_new(NULL);
    lp_append(line, point->measurement, ", ");
    for (cJSON* tag = point->tags ? point->tags->child : NULL; tag; tag = tag->next) {
        g_string_append_c(line, ',');
        lp_append(line, tag->string, ",= ");
        g_string_append_c(line, '=');
        lp_append(line, tag->valuestring, ",= ");
    }

    int fields = 0;
    for (cJSON* field = point->fields->child; field; field = field->next) {
        if (cJSON_IsNumber(field) && (isnan(field->valuedouble) || isinf(field->valuedouble)))
            continue; /* InfluxDB rejects NaN and Inf */
        if (!cJSON_IsNumber(field) && !cJSON_IsBool(field) && !cJSON_IsString(field))
            continue;
        g_string_append_c(line, fields++ ? ',' : ' ');
        lp_append(line, field->string, ",= ");
        g_string_append_c(line, '=');
        if (cJSON_IsNumber(field)) {
            /* Always a float, so a whole number never changes the field's type */
            g_string_append_printf(line, "%.6f", field->valuedouble);
        } else if (cJSON_IsBool(field)) {
            g_string_append(line, cJSON_IsTrue(field) ? "true" : "false");
        } else {
            g_string_append_c(line, '"');
            lp_append(line, field->valuestring, "\"\\");
            g_string_append_c(line, '"');
        }
    }

    if (fields) {
        g_string_append_printf(line, " %lld\n", point->timestamp);
        g_string_append(batch, line->str);
    }
    g_string_free(line, TRUE);
    return fields > 0;
}

static size_t keep_body(char* data, size_t size, size_t n, void* user) {
    GString* body = user;
    if (body->len < 512)
        g_string_append_len(body, data, MIN(size * n, 512 - body->len));
    return size * n;
}

int InfluxDB_Post(const InfluxDB_Config* config, const char* body, char* err, size_t err_size) {
    err[0] = '\0';
    if (!config->url || !*config->url || !config->org || !*config->org ||
        !config->bucket || !*config->bucket || !config->token || !*config->token) {
        snprintf(err, err_size, "URL, organization, bucket and token are all required");
        return 0;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        snprintf(err, err_size, "curl_easy_init failed");
        return 0;
    }

    /* A trailing slash would make the path //api/v2/write, which InfluxDB
     * answers with its web UI instead of writing. */
    size_t url_len = strlen(config->url);
    while (url_len > 0 && config->url[url_len - 1] == '/')
        url_len--;
    char* org    = curl_easy_escape(curl, config->org, 0);
    char* bucket = curl_easy_escape(curl, config->bucket, 0);
    char* write_url = g_strdup_printf("%.*s/api/v2/write?org=%s&bucket=%s&precision=ns",
                                      (int)url_len, config->url, org, bucket);
    curl_free(org);
    curl_free(bucket);

    char* auth_header = g_strdup_printf("Authorization: Token %s", config->token);
    struct curl_slist* headers = curl_slist_append(NULL, auth_header);
    headers = curl_slist_append(headers, "Content-Type: text/plain; charset=utf-8");

    GString* answer = g_string_new(NULL);
    curl_easy_setopt(curl, CURLOPT_URL, write_url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body ? body : "");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, keep_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, answer);

    CURLcode res = curl_easy_perform(curl);
    int success = 0;
    if (res != CURLE_OK) {
        snprintf(err, err_size, "%s", curl_easy_strerror(res));
    } else {
        long http_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
        if (http_code == 204) {
            success = 1;
        } else {
            /* InfluxDB explains a refusal in {"code":..., "message":...} */
            cJSON* json = cJSON_Parse(answer->str);
            const char* message = cJSON_GetStringValue(cJSON_GetObjectItem(json, "message"));
            if (message)
                snprintf(err, err_size, "HTTP %ld: %s", http_code, message);
            else if (http_code == 200)
                snprintf(err, err_size, "HTTP 200: not an InfluxDB v2 write API at this URL");
            else
                snprintf(err, err_size, "HTTP %ld", http_code);
            cJSON_Delete(json);
        }
    }

    g_string_free(answer, TRUE);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    g_free(auth_header);
    g_free(write_url);
    return success;
}

void InfluxDB_Point_Free(InfluxDB_Point* point) {
    if (!point) return;
    free(point->measurement);
    cJSON_Delete(point->tags);
    cJSON_Delete(point->fields);
    free(point);
}

void InfluxDB_Config_Copy(InfluxDB_Config* dst, const InfluxDB_Config* src) {
    dst->url     = strdup(src->url    ? src->url    : "");
    dst->org     = strdup(src->org    ? src->org    : "");
    dst->bucket  = strdup(src->bucket ? src->bucket : "");
    dst->token   = strdup(src->token  ? src->token  : "");
    dst->enabled = src->enabled;
}

void InfluxDB_Config_Free(InfluxDB_Config* config) {
    if (!config) return;
    free(config->url);    config->url    = NULL;
    free(config->org);    config->org    = NULL;
    free(config->bucket); config->bucket = NULL;
    free(config->token);  config->token  = NULL;
}
