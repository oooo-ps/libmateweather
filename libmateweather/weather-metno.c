/*
 * MET Norway Locationforecast provider.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <json-glib/json-glib.h>

#define MATEWEATHER_I_KNOW_THIS_IS_UNSTABLE
#include "weather.h"
#include "weather-priv.h"

/* debug
#include <stdio.h>

static void
metno_log (const char *fmt, ...)
{
    FILE *f = fopen ("/tmp/metno.log", "a");
    if (!f)
        return;
    va_list args;
    va_start (args, fmt);
    vfprintf (f, fmt, args);
    fprintf (f, "\n");
    va_end (args);
    fflush (f);
    fclose (f);
}*/

static JsonObject *
object_member (JsonObject *object,
               const gchar *name)
{
    if (object == NULL || !json_object_has_member (object, name))
        return NULL;

    return json_object_get_object_member (object, name);
}

static gboolean
number_member (JsonObject *object,
               const gchar *name,
               gdouble *value)
{
    if (object == NULL || !json_object_has_member (object, name))
        return FALSE;

    *value = json_object_get_double_member (object, name);
    return TRUE;
}

static void
metno_set_symbol (WeatherInfo *info,
                  const gchar *symbol)
{
    if (symbol == NULL)
        return;

    g_free (info->forecast);
    info->forecast = g_strdup (symbol);

    if (g_str_has_prefix (symbol, "clearsky")) {
        info->sky = SKY_CLEAR;
    } else if (g_str_has_prefix (symbol, "fair") ||
               g_str_has_prefix (symbol, "partlycloudy")) {
        info->sky = SKY_SCATTERED;
    } else if (g_str_has_prefix (symbol, "cloudy")) {
        info->sky = SKY_OVERCAST;
    } else if (g_str_has_prefix (symbol, "fog")) {
        info->sky = SKY_OVERCAST;
        info->cond.significant = TRUE;
        info->cond.phenomenon = PHENOMENON_FOG;
        info->cond.qualifier = QUALIFIER_NONE;
    } else if (g_str_has_prefix (symbol, "rain") ||
               g_str_has_prefix (symbol, "lightrain") ||
               g_str_has_prefix (symbol, "heavyrain")) {
        info->sky = SKY_SCATTERED;
        info->cond.significant = TRUE;
        info->cond.phenomenon = PHENOMENON_RAIN;
        info->cond.qualifier = QUALIFIER_NONE;
    } else if (g_str_has_prefix (symbol, "sleet")) {
        info->sky = SKY_SCATTERED;
        info->cond.significant = TRUE;
        info->cond.phenomenon = PHENOMENON_ICE_PELLETS;
        info->cond.qualifier = QUALIFIER_NONE;
    } else if (g_str_has_prefix (symbol, "snow") ||
               g_str_has_prefix (symbol, "lightsnow") ||
               g_str_has_prefix (symbol, "heavysnow")) {
        info->sky = SKY_SCATTERED;
        info->cond.significant = TRUE;
        info->cond.phenomenon = PHENOMENON_SNOW;
        info->cond.qualifier = QUALIFIER_NONE;
    } else if (g_str_has_prefix (symbol, "thunder")) {
        info->sky = SKY_SCATTERED;
        info->cond.significant = TRUE;
        info->cond.phenomenon = PHENOMENON_RAIN;
        info->cond.qualifier = QUALIFIER_THUNDERSTORM;
    }
}

static gboolean
metno_parse (const gchar *data,
             gsize length,
             WeatherInfo *info,
             GError **error)
{
    JsonParser *parser;
    JsonObject *root;
    JsonObject *properties;
    JsonObject *entry;
    JsonObject *data_object;
    JsonObject *instant;
    JsonObject *details;
    JsonObject *next_1_hours;
    JsonObject *summary;
    JsonArray *timeseries;
    const gchar *symbol = NULL;
    gdouble value;
    gboolean success = FALSE;

    parser = json_parser_new ();

    if (!json_parser_load_from_data (parser,
                                     data,
                                     (gssize) length,
                                     error))
        goto out;

    if (!JSON_NODE_HOLDS_OBJECT (json_parser_get_root (parser)))
        goto invalid_response;

    root = json_node_get_object (json_parser_get_root (parser));
    properties = object_member (root, "properties");

    if (properties == NULL ||
        !json_object_has_member (properties, "timeseries"))
        goto invalid_response;

    timeseries = json_object_get_array_member (properties, "timeseries");

    if (timeseries == NULL || json_array_get_length (timeseries) == 0)
        goto invalid_response;

    entry = json_array_get_object_element (timeseries, 0);
    data_object = object_member (entry, "data");
    instant = object_member (data_object, "instant");
    details = object_member (instant, "details");

    if (details == NULL ||
        !number_member (details, "air_temperature", &value))
        goto invalid_response;

    info->temp = TEMP_C_TO_F (value);

    if (number_member (details, "dew_point_temperature", &value))
        info->dew = TEMP_C_TO_F (value);

    if (number_member (details, "wind_speed", &value))
        info->windspeed = WINDSPEED_MS_TO_KNOTS (value);

    if (number_member (details, "wind_from_direction", &value)) {
        gint sector = (gint) (value / 22.5 + 0.5) % 16;
        info->wind = WIND_N + sector;
    }

    if (number_member (details,
                       "air_pressure_at_sea_level",
                       &value))
        info->pressure = value / 33.86;

    info->valid = TRUE;
    info->update = time (NULL);
    info->sky = SKY_INVALID;
    info->cond.significant = FALSE;
    info->cond.phenomenon = PHENOMENON_NONE;
    info->cond.qualifier = QUALIFIER_NONE;

    next_1_hours = object_member (data_object, "next_1_hours");
    summary = object_member (next_1_hours, "summary");

    if (summary != NULL &&
        json_object_has_member (summary, "symbol_code")) {
        symbol = json_object_get_string_member (summary,
                                                "symbol_code");
    }

    metno_set_symbol (info, symbol);
    success = TRUE;
    goto out;

invalid_response:
    g_set_error_literal (error,
                         G_IO_ERROR,
                         G_IO_ERROR_INVALID_DATA,
                         "Invalid or incomplete MET Norway forecast response");

out:
    g_object_unref (parser);
    return success;
}


static void
metno_finish (GObject *source,
              GAsyncResult *result,
              gpointer user_data)
{
    WeatherInfo *info = user_data;
    GError *error = NULL;
    GBytes *bytes;
    const gchar *body;
    gsize length;

    //metno_log ("metno_finish called");

    bytes = soup_session_send_and_read_finish (SOUP_SESSION (source),
                                               result,
                                               &error);

    if (error == NULL) {
        body = g_bytes_get_data (bytes, &length);
        //metno_log ("HTTP OK, bytes=%zu, head=%.120s", length, body ? body : "NULL");
        gboolean ok = metno_parse (body, length, info, &error);
        //metno_log ("metno_parse returned=%d, temp=%.2f", ok, info->temp);
        g_bytes_unref (bytes);
    }

    if (error != NULL) {
        //metno_log ("ERROR: %s", error->message);
        g_warning ("Failed to get MET Norway forecast: %s", error->message);
        request_done (info, error);
        g_error_free (error);
        return;
    }

    request_done (info, NULL);
}

void
metno_start_open (WeatherInfo *info)
{
    WeatherLocation *loc;
    gchar *url;
    SoupMessage *msg;
    gchar lat_buf[G_ASCII_DTOSTR_BUF_SIZE];
    gchar lon_buf[G_ASCII_DTOSTR_BUF_SIZE];

    //metno_log ("metno_start_open called: info=%p", (void *)info);
    g_return_if_fail (info != NULL);

    loc = info->location;
    if (loc == NULL) {
        //metno_log ("ABORT: loc is NULL");
        return;
    }

    if (!loc->latlon_valid) {
        //metno_log ("ABORT: latlon_valid is FALSE!");
        return;
    }

    g_ascii_formatd (lat_buf, sizeof (lat_buf), "%.4f", RADIANS_TO_DEGREES (loc->latitude));
    g_ascii_formatd (lon_buf, sizeof (lon_buf), "%.4f", RADIANS_TO_DEGREES (loc->longitude));

    url = g_strdup_printf (
        "https://api.met.no/weatherapi/locationforecast/2.0/compact"
        "?lat=%s&lon=%s",
        lat_buf,
        lon_buf);

    //metno_log ("GET %s", url);

    msg = soup_message_new ("GET", url);
    g_free (url);

    if (msg == NULL) {
        //metno_log ("ABORT: soup_message_new returned NULL");
        return;
    }

    soup_message_headers_append (
        soup_message_get_request_headers (msg),
        "User-Agent",
        "libmateweather/1.0 "
        "(https://github.com/mate-desktop/libmateweather)");

    info->requests_pending++;
    soup_session_send_and_read_async (info->session,
                                      msg,
                                      G_PRIORITY_DEFAULT,
                                      NULL,
                                      metno_finish,
                                      info);
    g_object_unref (msg);
}