static void wipe_secret(void *ptr, size_t size)
{
    volatile unsigned char *bytes = ptr;
    while (size--) *bytes++ = 0;
}

static bool store_sign_in(const char *catalog)
{
    char origin[URL_CAP], endpoint[URL_CAP], username[49] = "", password[257] = "";
    if (!store_catalog_origin(catalog, origin)) return false;
    if (*store_token && !strcmp(store_origin, origin)) return true;
    wipe_secret(store_token, sizeof store_token);
    if (!keyboard(username, sizeof username, "Usuário da loja privada")) return false;
    SwkbdConfig config;
    if (R_FAILED(swkbdCreate(&config, 0))) return false;
    swkbdConfigMakePresetPassword(&config);
    swkbdConfigSetGuideText(&config, "Senha da loja privada");
    swkbdConfigSetStringLenMax(&config, 128);
    Result input = swkbdShow(&config, password, sizeof password);
    swkbdClose(&config);
    if (R_FAILED(input)) {
        wipe_secret(password, sizeof password);
        return false;
    }
    cJSON *request = cJSON_CreateObject();
    cJSON *user = request ? cJSON_AddStringToObject(request, "user", username) : NULL;
    cJSON *secret = request ? cJSON_AddStringToObject(request, "password", password) : NULL;
    char *payload = user && secret ? cJSON_PrintUnformatted(request) : NULL;
    if (secret) wipe_secret(secret->valuestring, strlen(secret->valuestring));
    cJSON_Delete(request);
    wipe_secret(password, sizeof password);
    if (!payload) {
        snprintf(status, sizeof status, "Sem memória para iniciar a sessão.");
        return false;
    }
    draw_task("Entrando na loja", "Validando o acesso à loja privada.", NULL, NULL);
    snprintf(endpoint, sizeof endpoint, "%.*s/api/login", (int)sizeof endpoint - 11, origin);
    MemoryBuffer body = {0};
    long http_status = 0;
    bool valid = false;
    if (R_SUCCEEDED(socketInitializeDefault())) {
        CURL *curl = curl_easy_init();
        struct curl_slist *headers = curl_slist_append(NULL, "Content-Type: application/json");
        if (curl && headers) {
            curl_easy_setopt(curl, CURLOPT_URL, endpoint);
            curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
            curl_easy_setopt(curl, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
            curl_easy_setopt(curl, CURLOPT_CAINFO, DATA "/cacert.pem");
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload);
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, memory_data);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
            CURLcode result = curl_easy_perform(curl);
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
            if (result == CURLE_OK && http_status == 200 && body.data) {
                cJSON *reply = cJSON_Parse(body.data);
                cJSON *token = cJSON_GetObjectItemCaseSensitive(reply, "token");
                const char *value = cJSON_GetStringValue(token);
                if (value && strlen(value) == 64 && strspn(value, "0123456789abcdef") == 64) {
                    memcpy(store_token, value, 65);
                    snprintf(store_origin, sizeof store_origin, "%s", origin);
                    valid = true;
                }
                if (value) wipe_secret(token->valuestring, strlen(value));
                cJSON_Delete(reply);
            }
        }
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        socketExit();
    }
    if (body.data) wipe_secret(body.data, body.length);
    free(body.data);
    wipe_secret(payload, strlen(payload));
    cJSON_free(payload);
    if (!valid) snprintf(status, sizeof status, "%s", http_status == 401 ?
                         "Usuário ou senha da loja inválidos." : http_status == 429 ?
                         "Aguarde um minuto antes de tentar novamente." :
                         "Não foi possível entrar na loja. Confira a URL e a conexão.");
    return valid;
}
