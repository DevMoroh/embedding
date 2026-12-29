#ifndef TELEGRAM_H
#define TELEGRAM_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Надсилає текстове повідомлення через Telegram Bot API (метод sendMessage, HTTPS).
 * Wi-Fi має бути підключений. Виконується синхронно, 1-3 с; викликати із задачі зі стеком від 8 КБ.
 * token   - токен бота від @BotFather
 * chat_id - ID чату: користувач, група або канал (@name / -100...)
 * text    - текст повідомлення в UTF-8
 */
esp_err_t telegram_send(const char *token, const char *chat_id, const char *text);

#ifdef __cplusplus
}
#endif

#endif
