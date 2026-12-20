use std::ffi::{CStr, CString, c_char, c_void};
use std::ptr;
use std::sync::{Arc, Mutex};

use axum::extract::{Query, State};
use axum::http::{HeaderValue, StatusCode, header};
use axum::response::{Html, IntoResponse, Response};
use axum::routing::{get, post};
use axum::{Json, Router};
use serde::Deserialize;
use serde_json::json;
use tokio::net::TcpListener;
use tokio::sync::oneshot;

pub type QueryCallback = unsafe extern "C" fn(*const c_char, *mut c_void, *mut *mut c_char) -> *mut c_char;
pub type FreeStringCallback = unsafe extern "C" fn(*mut c_char);

#[derive(Clone)]
struct QueryBridge {
    query_cb: QueryCallback,
    free_cb: FreeStringCallback,
    user_data_addr: usize,
}

impl QueryBridge {
    fn execute_json(&self, sql: &str) -> Result<String, String> {
        let c_sql = CString::new(sql).map_err(|_| "SQL contained interior NUL byte".to_owned())?;
        let mut err_ptr: *mut c_char = ptr::null_mut();
        let res_ptr = unsafe { (self.query_cb)(c_sql.as_ptr(), self.user_data_addr as *mut c_void, &mut err_ptr) };

        if !err_ptr.is_null() {
            let msg = unsafe { CStr::from_ptr(err_ptr) }.to_string_lossy().into_owned();
            unsafe { (self.free_cb)(err_ptr) };
            if !res_ptr.is_null() {
                unsafe { (self.free_cb)(res_ptr) };
            }
            return Err(msg);
        }
        if res_ptr.is_null() {
            return Ok("[]".to_owned());
        }
        let body = unsafe { CStr::from_ptr(res_ptr) }.to_string_lossy().into_owned();
        unsafe { (self.free_cb)(res_ptr) };
        Ok(body)
    }
}

struct RunningServer {
    host: String,
    port: u16,
    shutdown_tx: Option<oneshot::Sender<()>>,
}

pub struct ServerStatus {
    pub running: bool,
    pub host: String,
    pub port: u16,
    pub url: String,
}

static SERVER: Mutex<Option<RunningServer>> = Mutex::new(None);

fn quote_sql(val: &str) -> Result<String, String> {
    if val.contains('\0') {
        return Err("parameter cannot contain NUL byte".to_owned());
    }
    Ok(format!("'{}'", val.replace('\'', "''")))
}

fn append_named_opt(args: &mut Vec<String>, name: &str, val: &Option<String>) -> Result<(), String> {
    if let Some(v) = val.as_deref().filter(|s| !s.is_empty()) {
        args.push(format!("{name} := {}", quote_sql(v)?));
    }
    Ok(())
}

fn json_response(body: String) -> Response {
    (
        StatusCode::OK,
        [(header::CONTENT_TYPE, HeaderValue::from_static("application/json"))],
        body,
    )
        .into_response()
}

fn error_response(status: StatusCode, msg: String) -> Response {
    (status, Json(json!({ "error": msg }))).into_response()
}

async fn run_sql(bridge: Arc<QueryBridge>, sql: String) -> Response {
    match tokio::task::spawn_blocking(move || bridge.execute_json(&sql)).await {
        Ok(Ok(body)) => json_response(body),
        Ok(Err(err)) => error_response(StatusCode::BAD_REQUEST, err),
        Err(err) => error_response(StatusCode::INTERNAL_SERVER_ERROR, err.to_string()),
    }
}

#[derive(Deserialize, Default)]
struct StorageParams {
    catalog_name: Option<String>,
    endpoint: Option<String>,
    region: Option<String>,
    access_key_id: Option<String>,
    secret_access_key: Option<String>,
}

impl StorageParams {
    fn append_to(&self, args: &mut Vec<String>) -> Result<(), String> {
        append_named_opt(args, "catalog_name", &self.catalog_name)?;
        append_named_opt(args, "endpoint", &self.endpoint)?;
        append_named_opt(args, "region", &self.region)?;
        append_named_opt(args, "access_key_id", &self.access_key_id)?;
        append_named_opt(args, "secret_access_key", &self.secret_access_key)?;
        Ok(())
    }
}

#[derive(Deserialize)]
struct PathQuery {
    path: String,
    limit: Option<i64>,
    #[serde(flatten)]
    storage: StorageParams,
}

#[derive(Deserialize)]
struct RootsQuery {
    catalog_name: Option<String>,
}

#[derive(Deserialize)]
struct PopulateRequest {
    root_path: String,
    target_dir: Option<String>,
    concurrency: Option<i64>,
    #[serde(flatten)]
    storage: StorageParams,
}

async fn health() -> impl IntoResponse {
    Json(json!({ "status": "ok" }))
}

const INDEX_HTML: &str = include_str!("../../ui/index.html");
const STYLES_CSS: &str = include_str!("../../ui/styles.css");
const APP_JS: &str = include_str!("../../ui/app.js");

async fn index() -> impl IntoResponse {
    Html(INDEX_HTML)
}

async fn styles_css() -> impl IntoResponse {
    ([(header::CONTENT_TYPE, HeaderValue::from_static("text/css; charset=utf-8"))], STYLES_CSS)
}

async fn app_js() -> impl IntoResponse {
    (
        [(header::CONTENT_TYPE, HeaderValue::from_static("application/javascript; charset=utf-8"))],
        APP_JS,
    )
}

async fn api_stat(State(bridge): State<Arc<QueryBridge>>, Query(q): Query<PathQuery>) -> Response {
    let mut args = match quote_sql(&q.path) {
        Ok(p) => vec![p],
        Err(e) => return error_response(StatusCode::BAD_REQUEST, e),
    };
    if let Err(e) = q.storage.append_to(&mut args) {
        return error_response(StatusCode::BAD_REQUEST, e);
    }
    run_sql(bridge, format!("SELECT * FROM fs_stat({})", args.join(", "))).await
}

async fn api_entries(State(bridge): State<Arc<QueryBridge>>, Query(q): Query<PathQuery>) -> Response {
    let mut args = match quote_sql(&q.path) {
        Ok(p) => vec![p],
        Err(e) => return error_response(StatusCode::BAD_REQUEST, e),
    };
    if let Some(limit) = q.limit {
        args.push(format!("limit := {limit}"));
    }
    if let Err(e) = q.storage.append_to(&mut args) {
        return error_response(StatusCode::BAD_REQUEST, e);
    }
    run_sql(bridge, format!("SELECT * FROM fs_list({})", args.join(", "))).await
}

async fn api_populate(State(bridge): State<Arc<QueryBridge>>, Json(req): Json<PopulateRequest>) -> Response {
    let mut args = match quote_sql(&req.root_path) {
        Ok(p) => vec![p],
        Err(e) => return error_response(StatusCode::BAD_REQUEST, e),
    };
    if let Err(e) = append_named_opt(&mut args, "target_dir", &req.target_dir) {
        return error_response(StatusCode::BAD_REQUEST, e);
    }
    if let Some(concurrency) = req.concurrency {
        args.push(format!("concurrency := {concurrency}"));
    }
    if let Err(e) = req.storage.append_to(&mut args) {
        return error_response(StatusCode::BAD_REQUEST, e);
    }
    run_sql(bridge, format!("SELECT * FROM fs_populate_cache({})", args.join(", "))).await
}

async fn api_roots(State(bridge): State<Arc<QueryBridge>>, Query(q): Query<RootsQuery>) -> Response {
    let prefix = match q.catalog_name.as_deref().filter(|s| !s.is_empty()) {
        Some(cat) => {
            if cat.contains('\0') {
                return error_response(StatusCode::BAD_REQUEST, "invalid catalog_name".to_owned());
            }
            format!("\"{}\".", cat.replace('"', "\"\""))
        }
        None => String::new(),
    };
    let sql = format!(
        "SELECT path, stats.size_bytes AS size_bytes, stats.file_count AS file_count \
         FROM {prefix}_fs_metadata.dir_metadata \
         ORDER BY length(path), path LIMIT 50"
    );
    match tokio::task::spawn_blocking(move || bridge.execute_json(&sql)).await {
        Ok(Ok(body)) => json_response(body),
        // Table not initialized yet: return empty list rather than an error.
        Ok(Err(_)) => json_response("[]".to_owned()),
        Err(err) => error_response(StatusCode::INTERNAL_SERVER_ERROR, err.to_string()),
    }
}

pub fn start(
    rt: &tokio::runtime::Runtime,
    host: String,
    port: u16,
    query_cb: QueryCallback,
    free_cb: FreeStringCallback,
    user_data_addr: usize,
) -> Result<ServerStatus, String> {
    let mut guard = SERVER.lock().map_err(|_| "UI server lock poisoned".to_owned())?;
    if let Some(running) = guard.as_ref() {
        return Err(format!(
            "UI server is already running at http://{}:{}",
            running.host, running.port
        ));
    }

    let bind_addr = format!("{host}:{port}");
    let listener = rt
        .block_on(TcpListener::bind(&bind_addr))
        .map_err(|e| format!("failed to bind UI server on '{bind_addr}': {e}"))?;
    let actual_port = listener
        .local_addr()
        .map_err(|e| format!("failed to read bound address: {e}"))?
        .port();

    let bridge = Arc::new(QueryBridge {
        query_cb,
        free_cb,
        user_data_addr,
    });

    let app = Router::new()
        .route("/", get(index))
        .route("/styles.css", get(styles_css))
        .route("/app.js", get(app_js))
        .route("/api/health", get(health))
        .route("/api/roots", get(api_roots))
        .route("/api/stat", get(api_stat))
        .route("/api/entries", get(api_entries))
        .route("/api/populate", post(api_populate))
        .with_state(bridge);

    let (shutdown_tx, shutdown_rx) = oneshot::channel::<()>();
    rt.spawn(async move {
        let _ = axum::serve(listener, app)
            .with_graceful_shutdown(async move {
                let _ = shutdown_rx.await;
            })
            .await;
    });

    let url = format!("http://{host}:{actual_port}");
    *guard = Some(RunningServer {
        host: host.clone(),
        port: actual_port,
        shutdown_tx: Some(shutdown_tx),
    });

    Ok(ServerStatus {
        running: true,
        host,
        port: actual_port,
        url,
    })
}

pub fn stop() -> Result<ServerStatus, String> {
    let mut guard = SERVER.lock().map_err(|_| "UI server lock poisoned".to_owned())?;
    if let Some(mut running) = guard.take() {
        if let Some(tx) = running.shutdown_tx.take() {
            let _ = tx.send(());
        }
    }
    Ok(ServerStatus {
        running: false,
        host: String::new(),
        port: 0,
        url: String::new(),
    })
}

pub fn status() -> Result<ServerStatus, String> {
    let guard = SERVER.lock().map_err(|_| "UI server lock poisoned".to_owned())?;
    if let Some(running) = guard.as_ref() {
        Ok(ServerStatus {
            running: true,
            host: running.host.clone(),
            port: running.port,
            url: format!("http://{}:{}", running.host, running.port),
        })
    } else {
        Ok(ServerStatus {
            running: false,
            host: String::new(),
            port: 0,
            url: String::new(),
        })
    }
}
