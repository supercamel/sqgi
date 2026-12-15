# HTTP and SQL

A minimal `site.nut` for `squeeze run site.nut` follows. The CLI supplies the app and event loop. An installed Squeeze module can also be embedded in a desktop application.

```squirrel
return function(app) {
    app.get("/items/:id", { public = true, bodyBytes = 0, output = { id = "string" } },
        @(req) { id = req.params.id })
}
```

- For a boolean response field declare `output = { ok = "bool" }` and return `{ ok = true }`. A mocked registration in `test.nut` can pass even when the real server rejects a schema. Start the listener and make a request. See [schema types](https://squeeze.readthedocs.io/en/latest/reference/json/).
- Make public access deliberate. Loopback includes other processes on the device. Authenticate private routes. Give mutations an input schema and byte limit, use `req.json()` and send the matching Origin in browser tests. Keep response projections narrow.
- Async handlers can `await`. Check `req.cancelled` before publishing a result. Set status with `res.status(404)`. Check success, missing records and malformed input.
- `local sql = import("sqsql.nut")`. Use `sql.withConnection(options, function(db) { ... })` for synchronous scripts. With an active event loop use `await sql.withConnectionAsync(options, async function(db) { ... })`.
- Bind values with `?` for SQLite, MySQL and MariaDB, and `$1`, `$2` for PostgreSQL. Use `one` for one row or null, `query` for rows, `scalar` for one field, `execute` for statement metadata. Names and sort directions need a fixed allowlist.
- One operation at a time per connection. Inside `db.transaction(function(tx) { ... })` use the provided `tx`. Await transaction operations sequentially in async code. Separate in-memory SQLite connections have separate stores. Use a file for persistence.
- A v3 SQLite package needs `sqsql` in `modules` and the appropriate target packages, including the SQLite runtime and async worker. Keep TCP TLS verification enabled for server databases.

[Route policies](https://squeeze.readthedocs.io/en/latest/reference/routes/) · [SQL API](https://sqsql.readthedocs.io/en/latest/reference/api/) · [Integrating both](https://sqsql.readthedocs.io/en/latest/guides/squeeze/)
