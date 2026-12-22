# SoundCloud internal API (`api-v2`) — справочник
Актуальность: **21 декабря 2026**. Это неофициальная карта внутреннего API, который вызывает веб-клиент SoundCloud.
Источник основной таблицы: таблица эндпоинтов из бандла веб-клиента `a-v2.sndcdn.com/assets/55-75195bf6.js`, полученного с `https://soundcloud.com/discover`. Дополнительно сверено с [soundcloud-protocol](https://github.com/KlugesBuch1/soundcloud-protocol) (измеренные маршруты, MIT) и кодом [soundcloud.py](https://github.com/7x11x13/soundcloud.py) (MIT). Это таблица маршрутов, а не гарантия, что каждый запрос для аккаунта пройдёт: API внутренний и меняется.
## Аутентификация и общие правила
- Все запросы к `api-v2.soundcloud.com` несут `client_id` (32 символа из JS-бандла сайта).
- Запросы от имени аккаунта несут `Authorization: OAuth <token>`; токен — cookie `oauth_token` на `.soundcloud.com`.
- Заголовки, которые шлёт веб-клиент: `Origin: https://soundcloud.com`, `Referer: https://soundcloud.com/`, `Accept: application/json, text/javascript, */*; q=0.01`.
- Списки обычно принимают `limit`, `offset`; в ответе есть `collection` и `next_href` (следующая страница) или объект-коллекция.
- DataDome (анти-бот) может отвечать `403` на записи (лайк, комментарий, подписка, плейлист). В приложении для этого есть `WebSession`: запись повторяется `fetch()` со страницы soundcloud.com в браузерном профиле пользователя. Не имитируйте браузер из Qt HTTP-стека.
- `api.soundcloud.com` (официальный API) — другой контур: ему нужны зарегистрированное приложение и отдельный OAuth; токен веб-сессии не является заменой.
- GraphQL: `POST https://graph.soundcloud.com/graphql?client_id=…`, тело `{operationName, query, variables}`, заголовок `Apollographql-Client-Name: v2`. Используется там, где REST не покрывает задачу (например, входящие комментарии и статистика).
## Комментарии
Чтение:
- `GET /tracks/{track_id}/comments` — параметры `threaded=1` (или `0`) **обязателен**, иначе 400; `limit`, `offset`.
- `GET /comments/{id}`, `GET /users/{id}/comments`.
- Ответ — коллекция комментариев. В комментарии: `id`, `body`, `timestamp` (мс от начала трека), `created_at`, `user_id`, `user`, `track_id`; поля `reply_to`/`replyTo` сейчас нет.
Запись:
- `POST /tracks/{track_id}/comments` — `body` и `timestamp`; нужен пользовательский токен. Веб-клиент отправляет их **form-urlencoded-телом** (`body=…&timestamp=…`), а не JSON. В нашем `SoundCloudApi` для этого добавлен `sendForm()`.
- `DELETE /comments/{id}` — удалить свой комментарий.
- `POST /comments/report` — пожаловаться.
Ответы на комментарии устроены как обычные комментарии с упоминанием: кнопка Reply на сайте подставляет в текст `@<permalink>: ` и ставит `timestamp` родительского комментария. Отдельного поля `reply_to` при создании нет; в списке ответы лежат плоско. Наша страница комментариев делает то же самое. Если в будущем сервер начнёт возвращать вложенность, её можно добавить поверх этой модели.
`CommentsPage` собирает иерархию сама: ответ с упоминанием `@<permalink>` вкладывается под комментарий этого автора с тем же `timestamp` (из нескольких подходящих берётся самый поздний, созданный раньше ответа); вложенные ответы обрабатываются так же. Если родитель ещё не загружен, ответ временно остаётся верхним уровнем и переезжает под него после подгрузки. Клик по `at m:ss` запускает трек с этой позиции (или перематывает уже играющий трек).
Входящие по всем своим трекам (без `track_id`) — GraphQL-запрос `UserTrackComments` (его использует `soundcloud-mcp`):
```graphql
query UserTrackComments($after: String) {
  userTrackCommentsWithReplies(after: $after) {
    comments { urn body createdAt trackTime track { urn title } user { urn permalink username permalinkUrl } }
    pageInfo { endCursor }
  }
}
```
## Recently played и Listening history
Чтение:
- `GET /me/play-history/tracks?limit=24` — «Listening history». В `collection` лежат обёртки `{played_at, track_id, track}`; дорожка может повторяться (это отдельные прослушивания). Домашняя полка «Recently played» берёт оттуда последние дорожки и убирает повторы.
- `GET /me/play-history/contexts?limit=…` — контексты прослушиваний (плейлист, станция и т. п.) с `played_at`, `context_urn`, `playlist`/`user`.
- `DELETE /me/play-history` — очистить историю прослушиваний.
Запись (проверено 21.12.2026):
- `POST /me/play-history` с JSON `{"track_urn": "soundcloud:tracks:<id>"}` возвращает `204`, но **сам по себе ничего не добавляет** в историю. Так же тихо игнорируется `204` с `context_urn`. Сначала должно уйти play-событие.
- Веб-клиент (и наш `SoundCloudApi::reportPlay`) сначала шлёт `POST /me?client_id=…` с телом:
  `{"events": [{"event": "audio", "version": "v1.27.47", "payload": {…}}], "sent_at": "<ISO8601>", "auth_token": "<OAuth token>"}`.
  В `payload` обязательны `anonymous_id` (непустой), `client_id: 46941`, `ts` (мс), данные трека `track`, `track_owner`, `track_length`, `track_authorization`, `player_type`, `preset`, `quality`, `protocol`, `action: "play"`, `trigger: "manual"`, `app_state: "foreground"`, `playhead_position: 0`. `user`, если указан, должен быть URN (`soundcloud:users:<id>`), а не числом. `session_id`, `analytics_id`, `app_version` и `url` можно не слать. Событие `audio_performance` для истории не обязательно: достаточно одного `audio` (один `audio_performance` без `audio` историю не меняет). Заголовок `Authorization: OAuth <token>` можно передавать вместе с `auth_token`.
- После успешного `audio`-события `POST /me/play-history` возвращает `204` и история обновляется. Повторный play той же дорожки в течение нескольких секунд сервер может не добавить (наблюдаемая дедупликация).
- Приложение обновляет Recently played и History сразу после успешного `POST /me/play-history` и перечитывает их при появлении окна/возврате фокуса. Пока окно активно, History опрашивается раз в 30 с, а Home — раз в 60 с; прокрученный список History фоновые обновления пропускают, чтобы не сбрасывать позицию. `playReported` из API — сигнал для QML.
- Внимание: мобильное приложение SoundCloud может показывать в Listening history записи, которых сервер ещё не отдаёт в `/me/play-history/tracks` (например, локальные или ещё не отправленные прослушивания). В проверке 21.12.2026 три трека с телефона отсутствовали на всех страницах серверной истории и в `/me/play-history/contexts`, хотя `Blade (Extended Mix)` с телефона там был. Десктопный клиент может показать только то, что отдаёт сервер; это не ошибка обновления списка.
## Аккаунт и настройки
- `GET /me`, `PUT /me` — профиль. Форма профиля на сайте сохраняет `username`, `permalink`, `description`, `first_name`, `last_name`, `city`, `country_code` (веб-модель `profile-settings`). Это плоские поля в теле запроса, без обёртки `user` (у модели `saveWithWrapper: false`).
- `POST /me/profile/avatar`, `DELETE /me/profile/avatar` — загрузка/удаление аватара; формат multipart нужно подтвердить отдельно.
- `GET /me/settings/privacy`, `PUT /me/settings/privacy` — `analytics_opt_in`, `communications_opt_in`, `targeted_advertising_opt_in`, `legislation`, `allows_messages_from_unfollowed_users`.
- `GET /users/{id}/settings`, `GET /users/{id}/notifications/preferences` — чтение; отдельных методов обновления в таблице нет.
- `GET /me/connected-applications`, `DELETE /me/connected-applications/{urn}` — подключённые приложения.
- `POST /users/{urn}/web-profiles` — ссылки на соцсети.
- `PUT /users/{urn}` — профиль другого типа (`userUpdate`); в веб-коде используется и для даты рождения.
- E-mail, пароль и 2FA в этой таблице не представлены: это сервис `api-auth`/`secure.soundcloud.com`, отдельный контур.
## Социальные действия
| Действие | Метод и путь | Примечание |
| --- | --- | --- |
| Лайк трека | `PUT` / `DELETE` `/users/{userId}/track_likes/{id}` | Уже используется в приложении. |
| Лайк плейлиста | `PUT` / `DELETE` `/users/{userId}/playlist_likes/{id}` | |
| Лайк системного плейлиста | `PUT` / `DELETE` `/users/{userId}/system_playlist_likes/{urn}` | |
| Репост трека | `PUT` / `DELETE` `/me/track_reposts/{id}` | |
| Репост плейлиста | `PUT` / `DELETE` `/me/playlist_reposts/{id}` | |
| Подписка | `POST` / `DELETE` `/me/followings/{id}` | Внутренний API: POST. На официальном API это PUT. |
| Блокировка | `PUT` / `DELETE` `/me/mutings/{urn}` | Query может включать `reported`, `remove_activities`. |

Списки: `GET /me/followings`, `/me/followers/ids`, `/me/track_likes/ids`, `/me/track_reposts/ids`, `/users/{id}/followers`, `/users/{id}/followings`, `/users/{id}/likes`, `/users/{id}/track_likes`.
## Плейлисты, сообщения, загрузка
- Плейлисты: `POST /playlists`, `PUT /playlists/{id}`, `DELETE /playlists/{id}`, `PUT /playlists/{urn}/artwork`; состав и поля меняются через `playlistUpdate` (`PUT /playlists/{id}`).
- Сообщения: не в этой таблице (классический модуль сообщений подгружается отдельно), но известны `GET /users/{me}/conversations`, `/users/{me}/conversations/unread`, `/users/{me}/conversations/{other}/messages`. Отправка сообщений в исследованных библиотеках не реализована.
- Загрузка треков: `POST /uploads/track-upload-policy`, `POST /uploads/{id}/track-transcoding`, `GET /uploads/{id}/track-transcoding`, далее presigned S3 и server actions. Это отдельная подсистема; для неё нужен web-session (`kosoymiki/soundcloud-mcp-server`) или официальный API.
## Готовые реализации для сверки
- [7x11x13/soundcloud.py](https://github.com/7x11x13/soundcloud.py) (MIT) — лучший Python-справочник по чтению: комментарии, GraphQL-реакции, диалоги, профили. Запись — только плейлисты.
- [music-assistant/SoundcloudPy](https://github.com/music-assistant/SoundcloudPy) (Apache-2.0) — асинхронное чтение, включая комментарии.
- [KlugesBuch1/soundcloud-protocol](https://github.com/KlugesBuch1/soundcloud-protocol) (MIT) — 27 измеренных маршрутов с примерами ответов.
- [cotlet-connect/soundcloud-mcp](https://github.com/cotlet-connect/soundcloud-mcp) (Elastic License 2.0) — актуальные GraphQL-запросы (`UserTrackComments`, `ArtistToolbarInsights`, `MyTracks`), чтение диалогов, запись трека.
- [kosoymiki/soundcloud-mcp-server](https://github.com/kosoymiki/soundcloud-mcp-server) (AGPL-3.0, TypeScript) — 55 инструментов, в том числе профиль, аватар, комментарии, социальные действия, загрузка; официальный API + web-session. Код не копировать без совместимости лицензий.
## Все маршруты из таблицы веб-клиента
Показаны имя, метод, сервис, путь и query-параметры из определения эндпоинта. `api-v2` — `https://api-v2.soundcloud.com`.
| # | Имя | Метод | Сервис | Путь | Query |
| ---: | --- | --- | --- | --- | --- |
| 1 | `activities` | GET | api-v2 | `/activities` |  |
| 2 | `activitiesFiltered` | GET | api-v2 | `/activities/:filter` |  |
| 3 | `albumsForTrack` | GET | api-v2 | `/tracks/:trackId/albums` |  |
| 4 | `announcements` | GET | api-v2 | `/announcements` |  |
| 5 | `audioAds` | GET | api-v2 | `/audio-ads` |  |
| 6 | `authorize` | POST | api-auth | `/oauth/authorize` |  |
| 7 | `authSettings` | GET | api-auth | `/settings` |  |
| 8 | `cancelSubscriptionTicketCreate` | POST | mobi-api | `/api/cancel-subscription-tickets` |  |
| 9 | `charts` | GET | api-v2 | `/charts` |  |
| 10 | `chartsSelections` | GET | api-v2 | `/charts/selections` |  |
| 11 | `comment` | GET | api-v2 | `/comments/:id` |  |
| 12 | `commentCreate` | POST | api-v2 | `/tracks/:track_id/comments` | `body`, `timestamp` |
| 13 | `commentDelete` | DELETE | api-v2 | `/comments/:id` |  |
| 14 | `commentReport` | POST | api-v2 | `/comments/report` |  |
| 15 | `connectLogin` | POST | api-auth | `/connect/session` |  |
| 16 | `connectTokenExchange` | POST | api-auth | `/connect/session/token` |  |
| 17 | `countFrontendErrors` | POST | api-v2 | `/errors` |  |
| 18 | `developerAppsChange` | PUT | api-v2 | `/apps` |  |
| 19 | `developerAppsCreate` | POST | api-v2 | `/apps/createFirst` |  |
| 20 | `developerAppsGet` | GET | api-v2 | `/apps` |  |
| 21 | `enabledFeatures` | GET | api-v2 | `/enabled-features` |  |
| 22 | `eventgateway` | POST | api-v2 | `/me` |  |
| 23 | `featuredProfiles` | GET | api-v2 | `/users/:id/featured-profiles` |  |
| 24 | `featuredTracks` | GET | api-v2 | `/featured_tracks/:pageName` |  |
| 25 | `featuredTracksFront` | GET | api-v2 | `/featured_tracks/:kind/:genre` |  |
| 26 | `feedPlaylistUpdate` | PUT | api-v2 | `/feed-playlists/:id` |  |
| 27 | `feedTrackUpdate` | PUT | api-v2 | `/feed-tracks/:urn` |  |
| 28 | `graphqlQuery` | POST | graphql | `/graphql` |  |
| 29 | `hasOAuthSession` | GET | api-auth | `/oauth/session` |  |
| 30 | `me` | GET | api-v2 | `/me` |  |
| 31 | `meAvatar` | POST | api-v2 | `/me/profile/avatar` |  |
| 32 | `meAvatarDelete` | DELETE | api-v2 | `/me/profile/avatar` |  |
| 33 | `meRightsholders` | GET | api-v2 | `/me/rightsholders` |  |
| 34 | `meUpdate` | PUT | api-v2 | `/me` |  |
| 35 | `mixedSelections` | GET | api-v2 | `/mixed-selections` |  |
| 36 | `myArtistShortcuts` | GET | api-v2 | `/me/artist-shortcuts` |  |
| 37 | `myArtistStory` | GET | api-v2 | `/me/artist-shortcuts/stories/:artist_urn` |  |
| 38 | `myArtistStoryReadUpdate` | POST | api-v2 | `/me/artist-shortcuts/read-updates` |  |
| 39 | `myConnections` | GET | api-v2 | `/me/connected-applications` |  |
| 40 | `myConnectionsDelete` | DELETE | api-v2 | `/me/connected-applications/:urn` |  |
| 41 | `myConnectionsDeleteAll` | DELETE | api-v2 | `/me/connected-applications` |  |
| 42 | `myEligibleMasteringTracks` | GET | api-v2 | `/me/mastering/eligible-tracks` |  |
| 43 | `myExternalIdentities` | GET | api-v2 | `/me/external-identities` |  |
| 44 | `myExternalIdentitiesCreateApple` | POST | api-v2 | `/me/external-identities/connect/apple` |  |
| 45 | `myExternalIdentitiesCreateFacebook` | POST | api-v2 | `/me/external-identities/connect/facebook` |  |
| 46 | `myExternalIdentitiesCreateGoogle` | POST | api-v2 | `/me/external-identities/connect/google` |  |
| 47 | `myExternalIdentitiesDelete` | DELETE | api-v2 | `/me/external-identities/:id` |  |
| 48 | `myFollowersIds` | GET | api-v2 | `/me/followers/ids` |  |
| 49 | `myFollowingsCreate` | POST | api-v2 | `/me/followings/:id` |  |
| 50 | `myFollowingsDelete` | DELETE | api-v2 | `/me/followings/:id` |  |
| 51 | `myFollowingsIds` | GET | api-v2 | `/users/:userId/followings/ids` |  |
| 52 | `myLibraryAll` | GET | api-v2 | `/me/library/all` |  |
| 53 | `myLibraryStations` | GET | api-v2 | `/me/library/stations` |  |
| 54 | `mySpamWarningsAck` | POST | api-v2 | `/me/spam_warnings/:urn/ack` |  |
| 55 | `oscpActiveContract` | GET | api-v2 | `/oscp/contracts/active/:id` |  |
| 56 | `oscpAvailableContract` | GET | api-v2 | `/oscp/contracts/available/:contract_type` |  |
| 57 | `oscpContractSign` | POST | api-v2 | `/oscp/contracts/sign/:contract_type` |  |
| 58 | `oscpPayoutCreate` | POST | api-v2 | `/oscp/payout` |  |
| 59 | `oscpStatus` | GET | api-v2 | `/oscp/status` |  |
| 60 | `oscpUser` | GET | api-v2 | `/oscp/user_info` |  |
| 61 | `oscpUserCreate` | POST | api-v2 | `/oscp/user_info` |  |
| 62 | `oscpUserUpdate` | PUT | api-v2 | `/oscp/user_info` |  |
| 63 | `paymentOrders` | GET | api-v2 | `/payments/orders/:type` |  |
| 64 | `paymentQuotations` | GET | api-v2 | `/payments/quotations/:category` |  |
| 65 | `paymentsConsumerSubscriptionsActive` | GET | api-v2 | `/payments/consumer-subscriptions/active` |  |
| 66 | `paymentsConsumerSubscriptionsLatest` | GET | api-v2 | `/payments/consumer-subscriptions/latest` |  |
| 67 | `paymentsOptInActiveCreatorSubscription` | POST | api-v2 | `/payments/creator_subscriptions/active/recurring` |  |
| 68 | `paymentsOptOutOfActiveCreatorSubscription` | DELETE | api-v2 | `/payments/creator_subscriptions/active/recurring` |  |
| 69 | `paymentsOptOutOfActiveSubscription` | DELETE | api-v2 | `/payments/consumer-subscriptions/active/recurring` |  |
| 70 | `paymentsSubscriptionsActive` | GET | api-v2 | `/payments/subscriptions/active` |  |
| 71 | `paymentsSubscriptionsLatest` | GET | api-v2 | `/payments/subscriptions/latest` |  |
| 72 | `playHistoryAdd` | POST | api-v2 | `/me/play-history` |  |
| 73 | `playHistoryClear` | DELETE | api-v2 | `/me/play-history` |  |
| 74 | `playHistoryContexts` | GET | api-v2 | `/me/play-history/contexts` |  |
| 75 | `playHistoryTracks` | GET | api-v2 | `/me/play-history/tracks` |  |
| 76 | `playlist` | GET | api-v2 | `/playlists/:id` |  |
| 77 | `playlistArtworkUpdate` | PUT | api-v2 | `/playlists/:urn/artwork` |  |
| 78 | `playlistCategory` | GET | api-v2 | `/playlists/:id/:category` |  |
| 79 | `playlistCreate` | POST | api-v2 | `/playlists` |  |
| 80 | `playlistDelete` | DELETE | api-v2 | `/playlists/:id` |  |
| 81 | `playlistDiscovery` | GET | api-v2 | `/playlists/discovery` |  |
| 82 | `playlistLikesCreate` | PUT | api-v2 | `/users/:userId/playlist_likes/:id` |  |
| 83 | `playlistLikesDelete` | DELETE | api-v2 | `/users/:userId/playlist_likes/:id` |  |
| 84 | `playlistLikesIds` | GET | api-v2 | `/me/playlist_likes/ids` |  |
| 85 | `playlistRepostsCreate` | PUT | api-v2 | `/me/playlist_reposts/:id` |  |
| 86 | `playlistRepostsDelete` | DELETE | api-v2 | `/me/playlist_reposts/:id` |  |
| 87 | `playlistRepostsIds` | GET | api-v2 | `/me/playlist_reposts/ids` |  |
| 88 | `playlistsForTrack` | GET | api-v2 | `/tracks/:trackId/playlists` |  |
| 89 | `playlistsWithoutAlbumsForTrack` | GET | api-v2 | `/tracks/:trackId/playlists_without_albums` |  |
| 90 | `playlistUpdate` | PUT | api-v2 | `/playlists/:id` |  |
| 91 | `privacySettings` | GET | api-v2 | `/me/settings/privacy` |  |
| 92 | `privacySettingsUpdate` | PUT | api-v2 | `/me/settings/privacy` |  |
| 93 | `promotedUploadTakeover` | GET | api-v2 | `/promoted/upload-takeover` |  |
| 94 | `promotedUploadText` | GET | api-v2 | `/promoted/upload-text` |  |
| 95 | `promotedUsers` | GET | api-v2 | `/promoted/users` |  |
| 96 | `recentTracks` | GET | api-v2 | `/recent-tracks/:tag` |  |
| 97 | `relatedSounds` | GET | api-v2 | `/tracks/:track_id/related` |  |
| 98 | `reportCopyrightInfringement` | POST | api-v2 | `/copyright_reports` |  |
| 99 | `reportErrors` | POST | web-errors | `/report-errors` |  |
| 100 | `reports` | GET | api-v2 | `/oscp/reports` |  |
| 101 | `reportsLinks` | GET | api-v2 | `/oscp/reports/:month/:program/:type` |  |
| 102 | `resolve` | GET | api-v2 | `/resolve` | url:"" |
| 103 | `search` | GET | api-v2 | `/search` |  |
| 104 | `searchCategory` | GET | api-v2 | `/search/:category` |  |
| 105 | `searchQueries` | GET | api-v2 | `/search/queries` |  |
| 106 | `searchSuggestTags` | GET | api-v2 | `/search/suggest/tags` |  |
| 107 | `secretLinkReset` | POST | api-v2 | `/:urn/secret_token/reset` |  |
| 108 | `shortcutsFollowings` | GET | api-v2 | `/me/shortcuts/followings` |  |
| 109 | `shortcutsOwnTracks` | GET | api-v2 | `/me/shortcuts/own-tracks` |  |
| 110 | `shortcutsTrackLikes` | GET | api-v2 | `/me/shortcuts/track-likes` |  |
| 111 | `signOut` | POST | api-auth | `/sign-out` |  |
| 112 | `smartNudges` | GET | api-v2 | `/smartnudges/banner/:id` | session_id:,analytics_id:,country_code: |
| 113 | `soundLikesCreate` | PUT | api-v2 | `/users/:userId/track_likes/:id` |  |
| 114 | `soundLikesDelete` | DELETE | api-v2 | `/users/:userId/track_likes/:id` |  |
| 115 | `soundLikesIds` | GET | api-v2 | `/me/track_likes/ids` |  |
| 116 | `soundRepostMetadata` | GET | api-v2 | `/me/track_reposts/:id` |  |
| 117 | `soundRepostsCreate` | PUT | api-v2 | `/me/track_reposts/:id` |  |
| 118 | `soundRepostsDelete` | DELETE | api-v2 | `/me/track_reposts/:id` |  |
| 119 | `soundRepostsIds` | GET | api-v2 | `/me/track_reposts/ids` |  |
| 120 | `soundRepostsUpdateCaption` | PUT | api-v2 | `/me/track_reposts/:id/caption` |  |
| 121 | `stream` | GET | api-v2 | `/stream` |  |
| 122 | `streamNotifications` | GET | api-v2 | `/stream/notifications` |  |
| 123 | `streamPosts` | GET | api-v2 | `/stream/posts` |  |
| 124 | `streamUserProfile` | GET | api-v2 | `/stream/users/:id` |  |
| 125 | `streamUserReposts` | GET | api-v2 | `/stream/users/:id/reposts` |  |
| 126 | `studentStatus` | GET | api-v2 | `/me/student-verification/status` |  |
| 127 | `systemPlaylist` | GET | api-v2 | `/system-playlists/:urn` |  |
| 128 | `systemPlaylistLikesCreate` | PUT | api-v2 | `/users/:userId/system_playlist_likes/:urn` |  |
| 129 | `systemPlaylistLikesDelete` | DELETE | api-v2 | `/users/:userId/system_playlist_likes/:urn` |  |
| 130 | `systemPlaylistLikesUrns` | GET | api-v2 | `/me/system_playlist_likes/urns` |  |
| 131 | `systemPlaylistPrivacy` | PUT | api-v2 | `/system-playlists/:urn/privacy` |  |
| 132 | `tagsSuggested` | GET | api-v2 | `/tags/suggested/:urn` |  |
| 133 | `tagsSuggestedCategory` | GET | api-v2 | `/tags/suggested/:category/:urn` |  |
| 134 | `targetedBanner` | GET | api-v2 | `/promomanager/banner/:id` | session_id:,analytics_id:,country_code: |
| 135 | `territoriesWhichRequireExplicitRightsholder` | GET | api-v2 | `/tracks/explicit-rightsholder-required-in` |  |
| 136 | `timeseriesTrack` | GET | api-v2 | `/users/:user_urn/tracks/:track_urn/stats/timeseries/:metric` | from:,to:,resolution: |
| 137 | `timeseriesUser` | GET | api-v2 | `/users/:user_urn/stats/timeseries/:metric` | from:,to:,resolution:,tracks: |
| 138 | `tokenExchange` | POST | secure | `/oauth/token` | grant_type:"authorization_code" |
| 139 | `tokenExchangeProxy` | POST | v2 | `/-/code-exchange` | grant_type:"authorization_code" |
| 140 | `tokenExchangeProxyWebi` | POST | webi | `/api/code-exchange` | grant_type:"authorization_code" |
| 141 | `tokenRefreshProxy` | POST | v2 | `/-/refresh-token` |  |
| 142 | `tokenRefreshProxyWebi` | POST | webi | `/api/refresh-token` |  |
| 143 | `topListsTrackStats` | GET | api-v2 | `/users/:user_urn/tracks/:track_urn/stats/top-lists/:metric/:by` | from:,to: |
| 144 | `topListsUserStats` | GET | api-v2 | `/users/:user_urn/stats/top-lists/:metric/:by` | from:,to: |
| 145 | `topTrackStats` | GET | api-v2 | `/users/:user_urn/tracks/:track_urn/stats/top/:metric/:by` | from:,to: |
| 146 | `topUserStats` | GET | api-v2 | `/users/:user_urn/stats/top/:metric/:by` | from:,to: |
| 147 | `totalsTrackStats` | GET | api-v2 | `/users/:user_urn/tracks/:track_urn/stats/totals/:metric` |  |
| 148 | `totalsUserStats` | GET | api-v2 | `/users/:user_urn/stats/totals/:metric` |  |
| 149 | `track` | GET | api-v2 | `/tracks/:urn` |  |
| 150 | `trackArtworkUpdate` | PUT | api-v2 | `/tracks/:urn/artwork` |  |
| 151 | `trackAsOwner` | GET | api-v2 | `/tracks/:urn` | representation:"owner" |
| 152 | `trackBatch` | GET | api-v2 | `/tracks` |  |
| 153 | `trackCategory` | GET | api-v2 | `/tracks/:id/:category` |  |
| 154 | `trackComments` | GET | api-v2 | `/tracks/:id/comments` | threaded:"0" |
| 155 | `trackCommentsFilterReplies` | GET | api-v2 | `/tracks/:id/comments` | threaded:"0" |
| 156 | `trackCommentsThreaded` | GET | api-v2 | `/tracks/:id/comments` | threaded:"1" |
| 157 | `trackCreate` | POST | api-v2 | `/tracks` |  |
| 158 | `trackDownload` | GET | api-v2 | `/tracks/:id/download` |  |
| 159 | `trackLevelTips` | GET | api-v2 | `/direct_support/track_level_tips` |  |
| 160 | `trackMasterInfo` | GET | api-v2 | `/tracks/:urn/master` |  |
| 161 | `trackPermalinkAvailability` | GET | api-v2 | `/track_permalink_availability` | permalink: |
| 162 | `trackUpdate` | PUT | api-v2 | `/tracks/:urn` |  |
| 163 | `trinityPublish` | GET | api-v2 | `/tpub/publish` |  |
| 164 | `trinitySubscribe` | GET | api-v2 | `/tsub/subscribe` |  |
| 165 | `trinityTokenExchange` | GET | api-v2 | `/tsub/token` |  |
| 166 | `uploadPolicyCreate` | POST | api-v2 | `/uploads/track-upload-policy` |  |
| 167 | `uploadTranscodingStatus` | GET | api-v2 | `/uploads/:id/track-transcoding` |  |
| 168 | `uploadTranscodingTrigger` | POST | api-v2 | `/uploads/:id/track-transcoding` |  |
| 169 | `user` | GET | api-v2 | `/users/:id` |  |
| 170 | `userAlbums` | GET | api-v2 | `/users/:id/albums` |  |
| 171 | `userAsOwner` | GET | api-v2 | `/users/:urn` | representation:"owner" |
| 172 | `userBlockings` | GET | api-v2 | `/me/mutings` |  |
| 173 | `userBlockingsCreate` | PUT | api-v2 | `/me/mutings/:urn` | reported:,remove_activities: |
| 174 | `userBlockingsDelete` | DELETE | api-v2 | `/me/mutings/:urn` |  |
| 175 | `userBlockingsIds` | GET | api-v2 | `/me/mutings/users/ids` |  |
| 176 | `userComments` | GET | api-v2 | `/users/:id/comments` |  |
| 177 | `userDelete` | POST | api-v2 | `/users/:urn/deletion` |  |
| 178 | `userFollowers` | GET | api-v2 | `/users/:id/followers` |  |
| 179 | `userFollowersFollowedBy` | GET | api-v2 | `/users/:id/followers/followed_by/:followed_by` |  |
| 180 | `userFollowings` | GET | api-v2 | `/users/:id/followings` |  |
| 181 | `userFollowingsNotFollowedBy` | GET | api-v2 | `/users/:id/followings/not_followed_by/:not_followed_by` |  |
| 182 | `userLikes` | GET | api-v2 | `/users/:id/likes` |  |
| 183 | `userNotificationsPreferences` | GET | api-v2 | `/users/:id/notifications/preferences` |  |
| 184 | `userPlaylists` | GET | api-v2 | `/users/:id/playlists` |  |
| 185 | `userPlaylistsWithoutAlbums` | GET | api-v2 | `/users/:id/playlists_without_albums` |  |
| 186 | `userRelatedArtists` | GET | api-v2 | `/users/:id/relatedartists` | creators_only: |
| 187 | `userSettings` | GET | api-v2 | `/users/:id/settings` |  |
| 188 | `userSpotlight` | GET | api-v2 | `/users/:id/spotlight` |  |
| 189 | `userToptracks` | GET | api-v2 | `/users/:id/toptracks` |  |
| 190 | `userTrackLikes` | GET | api-v2 | `/users/:id/track_likes` |  |
| 191 | `userTracks` | GET | api-v2 | `/users/:id/tracks` |  |
| 192 | `userUpdate` | PUT | api-v2 | `/users/:urn` |  |
| 193 | `userWebProfiles` | GET | api-v2 | `/users/:urn/web-profiles` |  |
| 194 | `userWebProfilesUpdate` | POST | api-v2 | `/users/:urn/web-profiles` |  |
| 195 | `verificationStatus` | GET | api-v2 | `/me/verified-profile` |  |
| 196 | `verificationSubmission` | POST | api-v2 | `/me/verified-profile` |  |
| 197 | `visuals` | POST | api-v2 | `/visuals` |  |
| 198 | `visualsPolicy` | GET | api-v2 | `/presign/visuals` |  |
| 199 | `whoToFollowUsers` | GET | api-v2 | `/me/suggested/users/who_to_follow` | view:"recommended-first" |
