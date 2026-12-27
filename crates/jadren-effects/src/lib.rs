//! Deterministic effect inference over verified Jadren HIR.

use std::collections::{BTreeMap, BTreeSet};

use jadren_hir::{HirBlock, HirExpression, HirExpressionKind, HirModule, HirStatement};
use jadren_lexer::Operator;
use jadren_resolve::{ResolutionOutput, SymbolId, SymbolKind, SymbolOrigin};
use jadren_source::Span;
use jadren_types::{Capability, TypeId, TypeKind, TypeStore};

/// Observable or safety-relevant behavior inferred from a function body.
#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
#[repr(u8)]
pub enum EffectKind {
    /// Reads through an explicit capability.
    Read = 0,
    /// Mutates an addressable place.
    Write = 1,
    /// Creates dynamic heap or region storage.
    Allocate = 2,
    /// Interacts with external input or output.
    Io = 3,
    /// May block the current execution context.
    Blocking = 4,
    /// Performs an atomic synchronization operation.
    Atomic = 5,
    /// Crosses an unsafe or currently unanalyzed call boundary.
    Unsafe = 6,
    /// May trigger a language panic.
    Panic = 7,
}

impl EffectKind {
    /// Stable display order for diagnostics and dumps.
    pub const ALL: [Self; 8] = [
        Self::Read,
        Self::Write,
        Self::Allocate,
        Self::Io,
        Self::Blocking,
        Self::Atomic,
        Self::Unsafe,
        Self::Panic,
    ];

    /// Canonical specification spelling.
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Read => "Read",
            Self::Write => "Write",
            Self::Allocate => "Allocate",
            Self::Io => "IO",
            Self::Blocking => "Blocking",
            Self::Atomic => "Atomic",
            Self::Unsafe => "Unsafe",
            Self::Panic => "Panic",
        }
    }
}

/// Compact deterministic set of [`EffectKind`] values. An empty set is `Pure`.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct EffectSet(u16);

impl EffectSet {
    /// Creates an empty, pure effect set.
    #[must_use]
    pub const fn pure() -> Self {
        Self(0)
    }

    /// Creates a set containing one effect.
    #[must_use]
    pub const fn one(effect: EffectKind) -> Self {
        Self(1 << effect as u8)
    }

    /// Returns whether the function has no inferred effects.
    #[must_use]
    pub const fn is_pure(self) -> bool {
        self.0 == 0
    }

    /// Returns whether one effect is present.
    #[must_use]
    pub const fn contains(self, effect: EffectKind) -> bool {
        self.0 & (1 << effect as u8) != 0
    }

    /// Adds one effect and returns whether the set changed.
    pub fn insert(&mut self, effect: EffectKind) -> bool {
        let before = self.0;
        self.0 |= 1 << effect as u8;
        self.0 != before
    }

    /// Adds every effect from another set and returns whether the set changed.
    pub fn union_with(&mut self, other: Self) -> bool {
        let before = self.0;
        self.0 |= other.0;
        self.0 != before
    }

    /// Iterates effects in stable specification order.
    pub fn iter(self) -> impl Iterator<Item = EffectKind> {
        EffectKind::ALL
            .into_iter()
            .filter(move |effect| self.contains(*effect))
    }
}

/// Direct and transitive effect summary for one HIR function.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct FunctionEffects {
    /// Function resolver identity.
    pub symbol: SymbolId,
    /// Source name retained for diagnostics and tooling.
    pub name: String,
    /// Effects caused directly by the body, excluding local callees.
    pub direct: EffectSet,
    /// Fixed-point union of direct effects and all reachable local callees.
    pub inferred: EffectSet,
    /// Direct local call edges in deterministic symbol order.
    pub calls: Vec<SymbolId>,
    /// Cross-file call edges represented by canonical symbol path.
    pub external_calls: Vec<String>,
    /// Function declaration range.
    pub span: Span,
}

/// Effect summaries for all functions in one verified HIR module.
#[derive(Clone, Debug, Default, Eq, PartialEq)]
pub struct EffectAnalysis {
    /// Functions in the same deterministic source order as HIR.
    pub functions: Vec<FunctionEffects>,
}

/// Source-level effect policy violation.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct EffectError {
    /// Stable diagnostic code.
    pub code: &'static str,
    /// Annotation or declaration range responsible for the policy.
    pub span: Span,
    /// Human-readable violation description.
    pub message: String,
}

impl EffectAnalysis {
    /// Looks up a function summary by resolver identity.
    #[must_use]
    pub fn function(&self, symbol: SymbolId) -> Option<&FunctionEffects> {
        self.functions
            .iter()
            .find(|function| function.symbol == symbol)
    }
}

/// Infers direct and transitive effects for every verified HIR function.
#[must_use]
pub fn infer_effects(
    module: &HirModule,
    resolution: &ResolutionOutput,
    types: &TypeStore,
) -> EffectAnalysis {
    let mut analysis = infer_effects_unresolved(module, resolution, types);
    apply_external_summaries(&mut analysis, &BTreeMap::new());
    analysis
}

/// Infers direct and local transitive effects while retaining cross-file call edges.
#[must_use]
pub fn infer_effects_unresolved(
    module: &HirModule,
    resolution: &ResolutionOutput,
    types: &TypeStore,
) -> EffectAnalysis {
    let local_symbols: BTreeSet<_> = module
        .functions
        .iter()
        .map(|function| function.symbol)
        .collect();
    let mut functions: Vec<_> = module
        .functions
        .iter()
        .map(|function| {
            let mut collector = Collector {
                resolution,
                types,
                local_symbols: &local_symbols,
                effects: EffectSet::pure(),
                calls: BTreeSet::new(),
                external_calls: BTreeSet::new(),
            };
            collector.block(&function.body);
            FunctionEffects {
                symbol: function.symbol,
                name: function.name.clone(),
                direct: collector.effects,
                inferred: collector.effects,
                calls: collector.calls.into_iter().collect(),
                external_calls: collector.external_calls.into_iter().collect(),
                span: function.span,
            }
        })
        .collect();

    let indexes: BTreeMap<_, _> = functions
        .iter()
        .enumerate()
        .map(|(index, function)| (function.symbol, index))
        .collect();
    loop {
        let previous: Vec<_> = functions.iter().map(|function| function.inferred).collect();
        let mut changed = false;
        for function in &mut functions {
            let mut inferred = function.direct;
            for callee in &function.calls {
                if let Some(index) = indexes.get(callee) {
                    inferred.union_with(previous[*index]);
                }
            }
            if inferred != function.inferred {
                function.inferred = inferred;
                changed = true;
            }
        }
        if !changed {
            break;
        }
    }

    EffectAnalysis { functions }
}

/// Recomputes transitive effects using portable summaries for cross-file calls.
/// Missing summaries are conservatively classified as [`EffectKind::Unsafe`].
pub fn apply_external_summaries(
    analysis: &mut EffectAnalysis,
    summaries: &BTreeMap<String, EffectSet>,
) {
    let indexes: BTreeMap<_, _> = analysis
        .functions
        .iter()
        .enumerate()
        .map(|(index, function)| (function.symbol, index))
        .collect();
    let mut previous: Vec<_> = analysis
        .functions
        .iter()
        .map(|function| function.direct)
        .collect();
    loop {
        let mut next = Vec::with_capacity(analysis.functions.len());
        for function in &analysis.functions {
            let mut inferred = function.direct;
            for callee in &function.calls {
                if let Some(index) = indexes.get(callee) {
                    inferred.union_with(previous[*index]);
                }
            }
            for path in &function.external_calls {
                if let Some(summary) = summaries.get(path) {
                    inferred.union_with(*summary);
                } else {
                    inferred.insert(EffectKind::Unsafe);
                }
            }
            next.push(inferred);
        }
        if next == previous {
            break;
        }
        previous = next;
    }
    for (function, inferred) in analysis.functions.iter_mut().zip(previous) {
        function.inferred = inferred;
    }
}

/// Checks implemented annotation constraints against inferred effects.
#[must_use]
pub fn check_effect_constraints(module: &HirModule, analysis: &EffectAnalysis) -> Vec<EffectError> {
    let mut errors = Vec::new();
    for function in &module.functions {
        let Some(effects) = analysis.function(function.symbol) else {
            continue;
        };
        if let Some(annotation) = function
            .annotations
            .iter()
            .find(|annotation| annotation.name == "noalloc")
        {
            if effects.inferred.contains(EffectKind::Allocate) {
                errors.push(EffectError {
                    code: "J0600",
                    span: annotation.span,
                    message: format!(
                        "@noalloc function `{}` transitively allocates dynamic storage",
                        function.name
                    ),
                });
            }
            if effects.inferred.contains(EffectKind::Unsafe) {
                errors.push(EffectError {
                    code: "J0601",
                    span: annotation.span,
                    message: format!(
                        "@noalloc function `{}` calls code without a proven effect summary",
                        function.name
                    ),
                });
            }
        }
        if let Some(annotation) = function
            .annotations
            .iter()
            .find(|annotation| annotation.name == "realtime")
        {
            for (effect, code, description) in [
                (
                    EffectKind::Allocate,
                    "J0610",
                    "transitively allocates dynamic storage",
                ),
                (EffectKind::Blocking, "J0611", "may block execution"),
                (
                    EffectKind::Unsafe,
                    "J0612",
                    "calls code without a proven real-time-safe effect summary",
                ),
                (EffectKind::Panic, "J0613", "may trigger a panic"),
            ] {
                if effects.inferred.contains(effect) {
                    errors.push(EffectError {
                        code,
                        span: annotation.span,
                        message: format!("@realtime function `{}` {description}", function.name),
                    });
                }
            }
        }
    }
    errors
}

/// Checks whether `@compute` functions belong to the portable compute subset.
#[must_use]
pub fn check_compute_constraints(
    module: &HirModule,
    analysis: &EffectAnalysis,
    types: &TypeStore,
) -> Vec<EffectError> {
    let mut errors = Vec::new();
    for function in &module.functions {
        let Some(annotation) = function
            .annotations
            .iter()
            .find(|annotation| annotation.name == "compute")
        else {
            continue;
        };
        let Some(effects) = analysis.function(function.symbol) else {
            continue;
        };
        for (effect, code, description) in [
            (EffectKind::Allocate, "J0620", "dynamic allocation"),
            (EffectKind::Io, "J0621", "I/O"),
            (EffectKind::Blocking, "J0622", "blocking execution"),
            (EffectKind::Unsafe, "J0623", "an unsafe or unproven call"),
            (EffectKind::Panic, "J0624", "a possible panic"),
        ] {
            if effects.inferred.contains(effect) {
                errors.push(EffectError {
                    code,
                    span: annotation.span,
                    message: format!(
                        "@compute function `{}` transitively contains {description}",
                        function.name
                    ),
                });
            }
        }
        for parameter in &function.parameters {
            if let Some(reason) = compute_type_violation(types, parameter.ty) {
                errors.push(EffectError {
                    code: "J0625",
                    span: parameter.span,
                    message: format!(
                        "@compute parameter `{}` uses unsupported {reason}",
                        parameter.name
                    ),
                });
            }
        }
        if let Some(reason) = compute_type_violation(types, function.result) {
            errors.push(EffectError {
                code: "J0625",
                span: function.span,
                message: format!(
                    "@compute function `{}` returns unsupported {reason}",
                    function.name
                ),
            });
        }
    }
    errors
}

fn compute_type_violation(types: &TypeStore, ty: TypeId) -> Option<&'static str> {
    match types.kind(ty) {
        Some(TypeKind::String | TypeKind::OwnedString) => Some("String data"),
        Some(TypeKind::Pointer(_)) => Some("raw pointer data"),
        Some(TypeKind::Function { .. }) => Some("first-class function data"),
        Some(TypeKind::Capability {
            capability: Capability::Owned,
            ..
        }) => Some("owned capability"),
        Some(TypeKind::Array { element, .. })
        | Some(TypeKind::Buffer(element))
        | Some(TypeKind::Slice(element))
        | Some(TypeKind::Option(element))
        | Some(TypeKind::Capability { inner: element, .. }) => {
            compute_type_violation(types, *element)
        }
        Some(TypeKind::Result { ok, error }) => {
            compute_type_violation(types, *ok).or_else(|| compute_type_violation(types, *error))
        }
        _ => None,
    }
}

struct Collector<'a> {
    resolution: &'a ResolutionOutput,
    types: &'a TypeStore,
    local_symbols: &'a BTreeSet<SymbolId>,
    effects: EffectSet,
    calls: BTreeSet<SymbolId>,
    external_calls: BTreeSet<String>,
}

impl Collector<'_> {
    fn block(&mut self, block: &HirBlock) {
        for statement in &block.statements {
            self.statement(statement);
        }
    }

    fn statement(&mut self, statement: &HirStatement) {
        match statement {
            HirStatement::Binding { value, .. } | HirStatement::Return { value, .. } => {
                if let Some(value) = value {
                    self.expression(value);
                }
            }
            HirStatement::Region { body, .. } => self.block(body),
            HirStatement::While {
                condition, body, ..
            } => {
                self.expression(condition);
                self.block(body);
            }
            HirStatement::For { iterable, body, .. } => {
                self.expression(iterable);
                self.block(body);
            }
            HirStatement::Break { .. } | HirStatement::Continue { .. } => {}
            HirStatement::Expression { expression, .. } => self.expression(expression),
        }
    }

    fn expression(&mut self, expression: &HirExpression) {
        match &expression.kind {
            HirExpressionKind::Name { .. } => self.capability_read(expression),
            HirExpressionKind::Literal(_) => {}
            HirExpressionKind::Unary { operand, .. }
            | HirExpressionKind::Cast {
                expression: operand,
            }
            | HirExpressionKind::Try { operand, .. }
            | HirExpressionKind::Group(operand) => self.expression(operand),
            HirExpressionKind::Binary {
                left,
                operator,
                right,
            } => {
                if is_assignment(*operator) {
                    self.lvalue(left);
                    self.expression(right);
                    self.effects.insert(EffectKind::Write);
                    if *operator != Operator::Assign {
                        self.expression(left);
                    }
                } else {
                    self.expression(left);
                    self.expression(right);
                }
                if matches!(
                    operator,
                    Operator::Slash
                        | Operator::Percent
                        | Operator::SlashAssign
                        | Operator::PercentAssign
                ) {
                    self.effects.insert(EffectKind::Panic);
                }
            }
            HirExpressionKind::Call { callee, arguments } => {
                for argument in arguments {
                    self.expression(argument);
                }
                self.call(callee);
            }
            HirExpressionKind::RegionAllocate { arguments, .. } => {
                self.effects.insert(EffectKind::Allocate);
                for argument in arguments {
                    self.expression(argument);
                }
            }
            HirExpressionKind::Field { base, .. } => self.expression(base),
            HirExpressionKind::Index { base, index } => {
                self.expression(base);
                self.expression(index);
                self.effects.insert(EffectKind::Panic);
            }
            HirExpressionKind::Array(elements) => {
                for element in elements {
                    self.expression(element);
                }
            }
            HirExpressionKind::Struct { fields, .. } => {
                for (_, value) in fields {
                    self.expression(value);
                }
            }
            HirExpressionKind::Block(block) => self.block(block),
            HirExpressionKind::If {
                condition,
                then_block,
                else_branch,
            } => {
                self.expression(condition);
                self.block(then_block);
                if let Some(branch) = else_branch {
                    self.expression(branch);
                }
            }
            HirExpressionKind::Match { value, arms } => {
                self.expression(value);
                for arm in arms {
                    if let Some(guard) = &arm.guard {
                        self.expression(guard);
                    }
                    self.expression(&arm.value);
                }
            }
            HirExpressionKind::Error => {
                self.effects.insert(EffectKind::Unsafe);
            }
        }
    }

    fn call(&mut self, callee: &HirExpression) {
        let HirExpressionKind::Name { name, symbol } = &callee.kind else {
            self.expression(callee);
            self.effects.insert(EffectKind::Unsafe);
            return;
        };
        match name.as_str() {
            "print" => {
                self.effects.insert(EffectKind::Io);
                self.effects.insert(EffectKind::Blocking);
                return;
            }
            "crypto_random_bytes_exact" => {
                // Reviewed synchronous OS entropy/loader boundary. Keep its
                // foreign initialization and latency conservative; callers
                // must never infer noalloc, realtime or compute support.
                self.effects.insert(EffectKind::Write);
                self.effects.insert(EffectKind::Allocate);
                self.effects.insert(EffectKind::Io);
                self.effects.insert(EffectKind::Blocking);
                return;
            }
            "crypto_sha256_exact"
            | "crypto_hmac_sha256_exact"
            | "crypto_password_pbkdf2_sha256_v1_exact"
            | "crypto_password_scrypt_dotaznik_v1_exact"
            | "crypto_equal_32_exact" => {
                // Reviewed host-only crypto calls remain opaque synchronous
                // boundaries, including the provider-free comparison.
                self.effects.insert(EffectKind::Read);
                if name != "crypto_equal_32_exact" {
                    self.effects.insert(EffectKind::Write);
                }
                self.effects.insert(EffectKind::Allocate);
                self.effects.insert(EffectKind::Io);
                self.effects.insert(EffectKind::Blocking);
                return;
            }
            "postgres_connect_start_exact"
            | "postgres_connect_poll"
            | "postgres_query_start_exact"
            | "postgres_query_poll_exact"
            | "postgres_transaction_start"
            | "postgres_connection_close" => {
                // Scalar-only calls also mutate private connection/loader state.
                // Provider allocation and latency stay conservative host effects.
                self.effects.insert(EffectKind::Read);
                self.effects.insert(EffectKind::Write);
                self.effects.insert(EffectKind::Allocate);
                self.effects.insert(EffectKind::Io);
                self.effects.insert(EffectKind::Blocking);
                return;
            }
            "filesystem_root_open_exact"
            | "filesystem_upload_begin_exact"
            | "filesystem_upload_write_exact"
            | "filesystem_upload_seal"
            | "filesystem_upload_publish_exact"
            | "filesystem_upload_abort"
            | "filesystem_upload_close"
            | "filesystem_root_close"
            | "filesystem_read_open_exact"
            | "filesystem_read_at_exact"
            | "filesystem_read_close" => {
                // Provider/pool state and synchronous disk calls stay opaque
                // host effects, including diagnostic-only release operations.
                self.effects.insert(EffectKind::Read);
                self.effects.insert(EffectKind::Write);
                self.effects.insert(EffectKind::Allocate);
                self.effects.insert(EffectKind::Io);
                self.effects.insert(EffectKind::Blocking);
                return;
            }
            "file_read_at_path"
            | "net_tcp_send_all"
            | "net_tcp_send_all_prefix"
            | "app_state_save_atomic_if_revision" => {
                // Preserve the conservative boundary for formerly unresolved
                // calls and explicitly account for their blocking host I/O.
                self.effects.insert(EffectKind::Unsafe);
                self.effects.insert(EffectKind::Io);
                self.effects.insert(EffectKind::Blocking);
                return;
            }
            "net_tcp_connect"
            | "net_tcp_connect_dns"
            | "net_tcp_listen"
            | "net_tcp_accept"
            | "net_tcp_send"
            | "net_tcp_send_prefix"
            | "net_tcp_receive"
            | "net_socket_set_timeout"
            | "net_socket_close"
            | "net_reactor_open"
            | "net_reactor_watch"
            | "net_reactor_unwatch"
            | "net_reactor_poll"
            | "net_reactor_event_socket"
            | "net_reactor_event_flags"
            | "net_reactor_event_user"
            | "net_reactor_error"
            | "net_reactor_close"
            | "net_reactor_submit_accept"
            | "net_reactor_submit_connect"
            | "net_reactor_submit_receive"
            | "net_reactor_submit_send"
            | "net_reactor_submit_receive_buffer"
            | "net_reactor_submit_send_buffer"
            | "net_reactor_submit_send_buffer_prefix"
            | "net_reactor_cancel"
            | "net_reactor_event_operation"
            | "net_reactor_event_bytes"
            | "http_session_open"
            | "http_session_open_chunked"
            | "http_session_open_tls"
            | "http_session_open_tls_chunked"
            | "http_session_accept"
            | "http_session_receive_request"
            | "http_session_send"
            | "http_session_send_prefix"
            | "http_session_close_connection"
            | "http_session_step"
            | "http_session_close"
            | "net_tls_open_client"
            | "net_tls_open_server"
            | "net_tls_open_server_paths"
            | "net_tls_step"
            | "net_tls_state"
            | "net_tls_error"
            | "net_tls_send"
            | "net_tls_send_prefix"
            | "net_tls_send_all_prefix"
            | "net_tls_receive"
            | "net_tls_close"
            | "file_exists"
            | "file_exists_path"
            | "file_path_valid"
            | "file_size"
            | "file_size_path"
            | "file_mtime_unix_nanos_path"
            | "file_read"
            | "file_read_at"
            | "file_read_text"
            | "file_read_exact"
            | "file_read_text_exact"
            | "file_write_at"
            | "file_write_prefix"
            | "file_write_prefix_path"
            | "file_write"
            | "file_write_text"
            | "file_append_text"
            | "file_append"
            | "file_delete"
            | "file_delete_path"
            | "file_flush"
            | "file_flush_path"
            | "directory_flush"
            | "file_lock"
            | "file_lock_path"
            | "file_lock_path_retry"
            | "file_unlock"
            | "file_replace_atomic"
            | "file_replace_atomic_paths"
            | "file_write_atomic"
            | "file_write_atomic_durable"
            | "file_copy"
            | "directory_exists"
            | "directory_create"
            | "directory_delete"
            | "directory_list"
            | "directory_list_ex"
            | "directory_list_ex_exact"
            | "ui_file_open_exact"
            | "ui_file_open_extension_exact"
            | "ui_file_save_exact"
            | "ui_file_save_suggested_exact"
            | "ui_file_save_extension_exact" => {
                // Socket operations are explicit blocking I/O. They are not
                // allowed to masquerade as pure calls in realtime/noalloc
                // paths; callers can isolate them behind an application task.
                self.effects.insert(EffectKind::Io);
                self.effects.insert(EffectKind::Blocking);
                return;
            }
            "app_scheduler_clear"
            | "app_scheduler_set"
            | "app_scheduler_cancel"
            | "app_scheduler_poll"
            | "app_scheduler_poll_exact"
            | "app_scheduler_next_due_exact"
            | "app_scheduler_write_exact"
            | "app_scheduler_load_exact"
            | "app_scheduler_count" => {
                // The application timer queue is a fixed-size, caller-driven
                // runtime object. It mutates bounded state but never allocates,
                // blocks, starts a worker or crosses an unknown FFI boundary.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "ui_event_queue_clear"
            | "ui_event_queue_count"
            | "ui_event_queue_capacity"
            | "ui_event_queue_dropped"
            | "ui_event_queue_peek_exact"
            | "ui_event_queue_poll_exact"
            | "ui_event_queue_poll_batch_exact" => {
                // The native UI event FIFO is fixed-size and caller-driven.
                // Polling consumes only after a complete capacity preflight;
                // no allocation, worker or hidden reactive loop is involved.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "app_data_snapshot_length" | "app_data_snapshot_length_if_revision" => {
                // Sizing serializes the bounded model into native scratch
                // storage but does not mutate the live state or caller-owned
                // memory. Keep it explicit and allocation-free.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "http_router_clear"
            | "http_router_add"
            | "http_router_add_exact"
            | "http_router_add_prefix"
            | "http_router_remove"
            | "http_router_remove_prefix"
            | "http_router_respond"
            | "http_router_respond_prefix"
            | "http_router_respond_chunked"
            | "http_router_respond_chunked_prefix"
            | "http_router_count"
            | "http_response_write_chunked"
            | "http_response_write_chunked_prefix"
            | "http_response_write_chunked_header"
            | "http_response_write_chunk"
            | "http_response_write_chunk_prefix"
            | "http_response_write_ex"
            | "http_response_write_prefix_ex"
            | "http_response_write_header"
            | "http_response_write_header_ex"
            | "http_response_write_cookie"
            | "http_response_write_cookie_ex"
            | "http_response_write_header_block"
            | "http_response_write_header_block_ex" => {
                // The HTTP router is a fixed-size, caller-driven dispatch table.
                // Route registration mutates bounded runtime state and response
                // generation writes only to the caller-owned output slice; no
                // allocation, blocking, worker or unknown FFI is involved.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "http_request_append" => {
                // Fragment accumulation writes only into the caller-owned
                // request buffer and never performs I/O or allocation.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "app_state_read_key_exact" => {
                // Key enumeration is a bounded read from process-local state;
                // the exact form writes only caller-owned output slices.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "ui_input_bind_app_state_exact" => {
                // Exact input binding mutates only the bounded retained UI
                // binding and its process-local app_state value. It does not
                // allocate, block or perform file/network I/O.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "ui_input_refresh_app_state_exact" => {
                // Exact refresh reads bounded app_state and mutates only the
                // retained input projection; no allocation or blocking I/O.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "ui_checkbox_refresh_app_state_exact"
            | "ui_select_refresh_app_state_exact"
            | "ui_list_refresh_app_state_exact"
            | "ui_table_refresh_app_state_exact" => {
                // Exact refresh reads one typed app_state slot and mutates
                // only the retained projection after the read succeeds.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "ui_app_bind_app_state_exact" | "ui_app_refresh_app_state_exact" => {
                // Exact retained binding/refresh performs only bounded
                // app_state reads and retained-projection/binding writes.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "http_request_consume_prefix" => {
                // Consuming a parsed frame shifts only the remaining bytes in
                // the caller-owned request buffer; it never performs I/O or allocation.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "http_request_is_complete_prefix"
            | "http_request_frame_length_prefix"
            | "http_request_keep_alive"
            | "http_request_target_decode_exact"
            | "http_form_param_exact_prefix"
            | "http_multipart_part_exact_prefix"
            | "http_route_match_prefix"
            | "http_response_status"
            | "http_response_status_prefix"
            | "http_response_header"
            | "http_response_header_prefix"
            | "http_response_body"
            | "http_response_body_prefix" => {
                // Request framing and the Connection header are parsed from a
                // caller-owned slice; response readers use the same pure,
                // bounded contract and have no I/O or mutable runtime state.
                return;
            }
            "app_list_export_csv"
            | "app_list_export_csv_exact"
            | "app_list_export_json_exact"
            | "app_table_export_csv"
            | "app_table_export_csv_exact"
            | "app_table_export_json_exact" => {
                // Bounded CSV/JSON generation reads the process-local list/table and
                // writes only the caller-owned output slice. It performs no
                // file I/O, allocation, blocking, or unknown FFI.
                self.effects.insert(EffectKind::Write);
                return;
            }
            "app_table_import_csv"
            | "app_table_import_csv_if_revision"
            | "app_list_import_csv"
            | "app_list_import_csv_if_revision"
            | "app_list_import_json_exact"
            | "app_list_import_json_exact_if_revision"
            | "app_table_import_json_exact"
            | "app_table_import_json_exact_if_revision" => {
                // Bounded parsing reads only the caller-owned input slice and
                // replaces one bounded process-local collection after validation.
                // It performs no file I/O, allocation, blocking, or unknown FFI.
                self.effects.insert(EffectKind::Read);
                self.effects.insert(EffectKind::Write);
                return;
            }
            "app_state_save"
            | "app_state_save_atomic"
            | "app_state_save_atomic_durable"
            | "app_state_save_atomic_durable_if_revision"
            | "app_state_load"
            | "app_list_save"
            | "app_list_save_atomic"
            | "app_list_export_csv_file_durable"
            | "app_list_export_csv_file_durable_if_revision"
            | "app_list_export_json_file_durable"
            | "app_list_export_json_file_durable_if_revision"
            | "app_list_load"
            | "app_list_import_json_file"
            | "app_list_import_json_file_if_revision"
            | "app_list_import_csv_file"
            | "app_list_import_csv_file_if_revision"
            | "app_table_save"
            | "app_table_save_atomic"
            | "app_table_export_csv_file_durable"
            | "app_table_export_csv_file_durable_if_revision"
            | "app_table_export_json_file_durable"
            | "app_table_export_json_file_durable_if_revision"
            | "app_table_load"
            | "app_table_import_csv_file"
            | "app_table_import_csv_file_if_revision"
            | "app_table_import_json_file"
            | "app_table_import_json_file_if_revision"
            | "app_data_tx_commit_durable"
            | "app_data_tx_commit_durable_retry"
            | "app_data_tx_commit_durable_retry_if_revision"
            | "app_data_tx_commit_durable_if_revision"
            | "app_data_tx_commit_durable_directory"
            | "app_data_tx_commit_durable_directory_if_revision"
            | "app_data_journal_append"
            | "app_data_journal_append_durable"
            | "app_data_journal_recover"
            | "app_data_journal_recover_compact"
            | "app_data_journal_recover_compact_durable"
            | "app_data_journal_compact_if_over_durable"
            | "app_data_journal_compact_if_needed_durable"
            | "app_data_journal_compact_if_frames_over_durable"
            | "app_data_journal_retain_last_durable"
            | "app_data_journal_recover_frame_durable"
            | "app_data_journal_count_frames_durable"
            | "app_data_journal_stats_durable"
            | "app_data_journal_maintenance_plan_durable"
            | "app_data_journal_maintenance_retry_durable"
            | "app_data_journal_frame_length_durable"
            | "app_data_journal_frame_span_durable"
            | "app_data_journal_build_index_durable"
            | "app_data_journal_index_lookup_durable"
            | "app_data_journal_index_export_csv_durable"
            | "app_data_journal_index_export_csv_file_durable"
            | "app_data_journal_index_range_durable"
            | "app_data_journal_index_read_page_durable"
            | "app_data_journal_read_frame_exact_durable"
            | "app_data_journal_read_latest_frame_exact_durable" => {
                self.effects.insert(EffectKind::Io);
                self.effects.insert(EffectKind::Blocking);
                return;
            }
            "assert_eq" => {
                self.effects.insert(EffectKind::Panic);
                return;
            }
            "vector_splat2" | "vector_load2" | "vector_store2" | "vector_splat3"
            | "vector_load3" | "vector_store3" | "vector_splat4" | "vector_load4"
            | "vector_store4" | "vector_splat8" | "vector_load8" | "vector_store8" => {
                // These are lowered to checked, target-neutral JIR vector
                // instructions; they do not allocate or call unknown code.
                return;
            }
            "jadren_rt_math_acos_f32"
            | "jadren_rt_math_sin_f32"
            | "jadren_rt_math_cos_f32"
            | "jadren_rt_math_sqrt_f32" => {
                // The fixed-name runtime math bridge is an allocation-free,
                // non-blocking C ABI contract. Treating it as pure here lets
                // native kernels retain @noalloc without weakening the
                // conservative unknown-FFI rule below.
                return;
            }
            _ => {}
        }
        let Some(symbol) = symbol else {
            self.effects.insert(EffectKind::Unsafe);
            return;
        };
        if self.local_symbols.contains(symbol) {
            self.calls.insert(*symbol);
            return;
        }
        let Some(symbol) = self.resolution.symbol(*symbol) else {
            self.effects.insert(EffectKind::Unsafe);
            return;
        };
        if symbol.kind == SymbolKind::EnumVariant {
            return;
        }
        if symbol.kind == SymbolKind::Function
            && symbol.origin == SymbolOrigin::Imported
            && let Some(path) = &symbol.canonical_path
        {
            self.external_calls.insert(path.clone());
        } else if matches!(symbol.kind, SymbolKind::BuiltinValue | SymbolKind::Function)
            || symbol.origin == SymbolOrigin::Imported
        {
            self.effects.insert(EffectKind::Unsafe);
        }
    }

    fn lvalue(&mut self, expression: &HirExpression) {
        match &expression.kind {
            HirExpressionKind::Field { base, .. } => self.lvalue(base),
            HirExpressionKind::Index { base, index } => {
                self.lvalue(base);
                self.expression(index);
                self.effects.insert(EffectKind::Panic);
            }
            HirExpressionKind::Group(inner) => self.lvalue(inner),
            _ => {}
        }
    }

    fn capability_read(&mut self, expression: &HirExpression) {
        if matches!(
            self.types.kind(expression.ty),
            Some(TypeKind::Capability {
                capability: Capability::Read | Capability::Write,
                ..
            })
        ) {
            self.effects.insert(EffectKind::Read);
        }
    }
}

const fn is_assignment(operator: Operator) -> bool {
    matches!(
        operator,
        Operator::Assign
            | Operator::PlusAssign
            | Operator::MinusAssign
            | Operator::StarAssign
            | Operator::SlashAssign
            | Operator::PercentAssign
    )
}

#[cfg(test)]
mod tests {
    use jadren_hir::lower_hir;
    use jadren_lexer::lex;
    use jadren_parser::parse;
    use jadren_resolve::resolve;
    use jadren_source::SourceManager;
    use jadren_typeck::check_types;

    use super::{EffectKind, check_compute_constraints, check_effect_constraints, infer_effects};

    #[test]
    fn infers_direct_and_transitive_effects_to_fixed_point() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "effects.jdn",
                "module test; fn top() { wrapper() } fn pure(value: Int32) -> Int32 { return value + value } fn allocate() { region frame { let values: Buffer<Int32> = frame.allocate(4) } } fn wrapper() { allocate() } fn inspect(data: read Buffer<Int32>) -> Int32 { return data[0] } fn update(data: write Buffer<Int32>) { data[0] = 1 } fn display(value: Int32) { print(value) } fn verify(value: Int32) { assert_eq(value, value) }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);

        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let by_name = |name: &str| {
            effects
                .functions
                .iter()
                .find(|function| function.name == name)
                .expect("function")
        };
        assert!(by_name("pure").inferred.is_pure());
        assert!(by_name("allocate").direct.contains(EffectKind::Allocate));
        assert!(by_name("wrapper").direct.is_pure());
        assert!(by_name("wrapper").inferred.contains(EffectKind::Allocate));
        assert!(by_name("top").inferred.contains(EffectKind::Allocate));
        assert!(by_name("inspect").inferred.contains(EffectKind::Read));
        assert!(by_name("inspect").inferred.contains(EffectKind::Panic));
        assert!(by_name("update").inferred.contains(EffectKind::Write));
        assert!(by_name("display").inferred.contains(EffectKind::Io));
        assert!(by_name("verify").inferred.contains(EffectKind::Panic));
    }

    #[test]
    fn crypto_random_exact_has_conservative_direct_and_transitive_effects() {
        let mut sources = SourceManager::new();
        let id = sources.add(
            "crypto-effects.jdn",
            "module test; fn entropy(output: write Slice<UInt8>) -> Int32 { return crypto_random_bytes_exact(output) } fn wrapper(output: write Slice<UInt8>) -> Int32 { return entropy(output) }",
        ).expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        for name in ["entropy", "wrapper"] {
            let summary = effects
                .functions
                .iter()
                .find(|function| function.name == name)
                .expect("summary");
            for effect in [
                EffectKind::Write,
                EffectKind::Allocate,
                EffectKind::Io,
                EffectKind::Blocking,
            ] {
                assert!(summary.inferred.contains(effect), "{name}: {summary:?}");
            }
            assert!(
                !summary.inferred.contains(EffectKind::Unsafe),
                "{summary:?}"
            );
        }
    }

    #[test]
    fn crypto_random_exact_rejects_direct_and_transitive_restricted_effects() {
        for (annotation, required_codes) in [
            ("noalloc", &["J0600"][..]),
            ("realtime", &["J0610", "J0611"][..]),
            ("compute", &["J0620", "J0621", "J0622"][..]),
        ] {
            let mut sources = SourceManager::new();
            let id = sources.add("crypto-constraints.jdn", format!(
                "module test; fn entropy(output: write Slice<UInt8>) -> Int32 {{ return crypto_random_bytes_exact(output) }} @{annotation} fn direct(output: write Slice<UInt8>) -> Int32 {{ return crypto_random_bytes_exact(output) }} @{annotation} fn transitive(output: write Slice<UInt8>) -> Int32 {{ return entropy(output) }}",
            )).expect("source");
            let source = sources.get(id).expect("source");
            let lexed = lex(source);
            let parsed = parse(source, &lexed.tokens);
            assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
            let resolution = resolve(source, &parsed.file);
            assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
            let checked = check_types(source, &parsed.file, &resolution);
            assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
            let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
            assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
            let effects = infer_effects(&lowered.module, &resolution, &checked.types);
            let errors = if annotation == "compute" {
                check_compute_constraints(&lowered.module, &effects, &checked.types)
            } else {
                check_effect_constraints(&lowered.module, &effects)
            };
            for name in ["direct", "transitive"] {
                for code in required_codes {
                    assert!(
                        errors
                            .iter()
                            .any(|error| error.code == *code && error.message.contains(name)),
                        "{annotation}/{name}/{code}: {errors:?}"
                    );
                }
            }
            assert!(
                errors
                    .iter()
                    .all(|error| !matches!(error.code, "J0601" | "J0612" | "J0623")),
                "reviewed safe boundary must not become unknown FFI: {errors:?}"
            );
        }
    }

    #[test]
    fn crypto_password_exact_has_conservative_directional_and_transitive_effects() {
        for (builtin, arguments, writes_output) in [
            ("crypto_sha256_exact", "input, output", true),
            ("crypto_hmac_sha256_exact", "input, input, output", true),
            (
                "crypto_password_pbkdf2_sha256_v1_exact",
                "input, input, output",
                true,
            ),
            (
                "crypto_password_scrypt_dotaznik_v1_exact",
                "input, input, output",
                true,
            ),
            ("crypto_equal_32_exact", "input, input", false),
        ] {
            let mut sources = SourceManager::new();
            let id = sources.add("crypto-password-effects.jdn", format!(
                "module test; fn primitive(input: read Slice<UInt8>, output: write Slice<UInt8>) -> Int32 {{ return {builtin}({arguments}) }} fn wrapper(input: read Slice<UInt8>, output: write Slice<UInt8>) -> Int32 {{ return primitive(input, output) }}",
            )).expect("source");
            let source = sources.get(id).expect("source");
            let lexed = lex(source);
            let parsed = parse(source, &lexed.tokens);
            assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
            let resolution = resolve(source, &parsed.file);
            assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
            let checked = check_types(source, &parsed.file, &resolution);
            assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
            let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
            assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
            let effects = infer_effects(&lowered.module, &resolution, &checked.types);
            for name in ["primitive", "wrapper"] {
                let summary = effects
                    .functions
                    .iter()
                    .find(|function| function.name == name)
                    .expect("summary");
                for effect in [
                    EffectKind::Read,
                    EffectKind::Allocate,
                    EffectKind::Io,
                    EffectKind::Blocking,
                ] {
                    assert!(
                        summary.inferred.contains(effect),
                        "{builtin}/{name}: {summary:?}"
                    );
                }
                assert_eq!(
                    summary.inferred.contains(EffectKind::Write),
                    writes_output,
                    "{builtin}/{name}: {summary:?}"
                );
                assert!(
                    !summary.inferred.contains(EffectKind::Unsafe),
                    "{summary:?}"
                );
                if name == "primitive" {
                    assert_eq!(summary.direct.contains(EffectKind::Write), writes_output);
                    assert!(summary.direct.contains(EffectKind::Read));
                }
            }
        }
    }

    #[test]
    fn crypto_password_exact_rejects_direct_and_transitive_restricted_effects() {
        for (builtin, arguments) in [
            ("crypto_sha256_exact", "input, output"),
            ("crypto_hmac_sha256_exact", "input, input, output"),
            (
                "crypto_password_pbkdf2_sha256_v1_exact",
                "input, input, output",
            ),
            (
                "crypto_password_scrypt_dotaznik_v1_exact",
                "input, input, output",
            ),
            ("crypto_equal_32_exact", "input, input"),
        ] {
            for (annotation, required_codes) in [
                ("noalloc", &["J0600"][..]),
                ("realtime", &["J0610", "J0611"][..]),
                ("compute", &["J0620", "J0621", "J0622"][..]),
            ] {
                let mut sources = SourceManager::new();
                let id = sources.add("crypto-password-constraints.jdn", format!(
                    "module test; fn primitive(input: read Slice<UInt8>, output: write Slice<UInt8>) -> Int32 {{ return {builtin}({arguments}) }} @{annotation} fn direct(input: read Slice<UInt8>, output: write Slice<UInt8>) -> Int32 {{ return {builtin}({arguments}) }} @{annotation} fn transitive(input: read Slice<UInt8>, output: write Slice<UInt8>) -> Int32 {{ return primitive(input, output) }}",
                )).expect("source");
                let source = sources.get(id).expect("source");
                let lexed = lex(source);
                let parsed = parse(source, &lexed.tokens);
                assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
                let resolution = resolve(source, &parsed.file);
                assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
                let checked = check_types(source, &parsed.file, &resolution);
                assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
                let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
                assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
                let effects = infer_effects(&lowered.module, &resolution, &checked.types);
                let errors = if annotation == "compute" {
                    check_compute_constraints(&lowered.module, &effects, &checked.types)
                } else {
                    check_effect_constraints(&lowered.module, &effects)
                };
                for name in ["direct", "transitive"] {
                    for code in required_codes {
                        assert!(
                            errors
                                .iter()
                                .any(|error| error.code == *code && error.message.contains(name)),
                            "{builtin}/{annotation}/{name}/{code}: {errors:?}"
                        );
                    }
                }
                assert!(
                    errors
                        .iter()
                        .all(|error| !matches!(error.code, "J0601" | "J0612" | "J0623")),
                    "reviewed boundary is safe, not unknown FFI: {errors:?}"
                );
            }
        }
    }

    fn filesystem_effect_cases() -> [(&'static str, &'static str, &'static str); 11] {
        [
            (
                "filesystem_root_open_exact",
                "input: read Slice<UInt8>, identity: read Slice<UInt8>, output: write Slice<UInt8>, diagnostic: write Slice<UInt8>",
                "input, identity, output, diagnostic",
            ),
            (
                "filesystem_upload_begin_exact",
                "handle: UInt64, input: read Slice<UInt8>, length: UInt64, output: write Slice<UInt8>, diagnostic: write Slice<UInt8>",
                "handle, input, length, output, diagnostic",
            ),
            (
                "filesystem_upload_write_exact",
                "handle: UInt64, input: read Slice<UInt8>, diagnostic: write Slice<UInt8>",
                "handle, input, diagnostic",
            ),
            (
                "filesystem_upload_seal",
                "handle: UInt64, length: UInt64, diagnostic: write Slice<UInt8>",
                "handle, length, diagnostic",
            ),
            (
                "filesystem_upload_publish_exact",
                "handle: UInt64, input: read Slice<UInt8>, diagnostic: write Slice<UInt8>",
                "handle, input, diagnostic",
            ),
            (
                "filesystem_upload_abort",
                "handle: UInt64, diagnostic: write Slice<UInt8>",
                "handle, diagnostic",
            ),
            (
                "filesystem_upload_close",
                "handle: UInt64, diagnostic: write Slice<UInt8>",
                "handle, diagnostic",
            ),
            (
                "filesystem_root_close",
                "handle: UInt64, diagnostic: write Slice<UInt8>",
                "handle, diagnostic",
            ),
            (
                "filesystem_read_open_exact",
                "handle: UInt64, path: read Slice<UInt8>, reader: write Slice<UInt8>, size: write Slice<UInt8>, diagnostic: write Slice<UInt8>",
                "handle, path, reader, size, diagnostic",
            ),
            (
                "filesystem_read_at_exact",
                "handle: UInt64, offset: UInt64, output: write Slice<UInt8>, count: write Slice<UInt8>, diagnostic: write Slice<UInt8>",
                "handle, offset, output, count, diagnostic",
            ),
            (
                "filesystem_read_close",
                "handle: UInt64, diagnostic: write Slice<UInt8>",
                "handle, diagnostic",
            ),
        ]
    }

    #[test]
    fn filesystem_calls_have_conservative_direct_and_transitive_effects() {
        for (builtin, declaration, arguments) in filesystem_effect_cases() {
            let mut sources = SourceManager::new();
            let id = sources.add("filesystem-effects.jdn", format!(
                "module test; fn primitive({declaration}) -> Int32 {{ return {builtin}({arguments}) }} fn wrapper({declaration}) -> Int32 {{ return primitive({arguments}) }}",
            )).expect("source");
            let source = sources.get(id).expect("source");
            let lexed = lex(source);
            let parsed = parse(source, &lexed.tokens);
            assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
            let resolution = resolve(source, &parsed.file);
            assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
            let checked = check_types(source, &parsed.file, &resolution);
            assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
            let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
            assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
            let effects = infer_effects(&lowered.module, &resolution, &checked.types);
            let expected = [
                EffectKind::Read,
                EffectKind::Write,
                EffectKind::Allocate,
                EffectKind::Io,
                EffectKind::Blocking,
            ];
            for name in ["primitive", "wrapper"] {
                let summary = effects
                    .functions
                    .iter()
                    .find(|function| function.name == name)
                    .expect("summary");
                assert_eq!(
                    summary.inferred.iter().collect::<Vec<_>>(),
                    expected,
                    "{builtin}/{name}"
                );
                if name == "primitive" {
                    assert_eq!(
                        summary.direct.iter().collect::<Vec<_>>(),
                        expected,
                        "{builtin}/direct"
                    );
                }
            }
        }
    }

    #[test]
    fn filesystem_calls_reject_direct_and_transitive_restricted_effects() {
        for (builtin, declaration, arguments) in filesystem_effect_cases() {
            for (annotation, required_codes) in [
                ("noalloc", &["J0600"][..]),
                ("realtime", &["J0610", "J0611"][..]),
                ("compute", &["J0620", "J0621", "J0622"][..]),
            ] {
                let mut sources = SourceManager::new();
                let id = sources.add("filesystem-constraints.jdn", format!(
                    "module test; fn primitive({declaration}) -> Int32 {{ return {builtin}({arguments}) }} @{annotation} fn direct({declaration}) -> Int32 {{ return {builtin}({arguments}) }} @{annotation} fn transitive({declaration}) -> Int32 {{ return primitive({arguments}) }}",
                )).expect("source");
                let source = sources.get(id).expect("source");
                let lexed = lex(source);
                let parsed = parse(source, &lexed.tokens);
                assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
                let resolution = resolve(source, &parsed.file);
                assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
                let checked = check_types(source, &parsed.file, &resolution);
                assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
                let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
                assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
                let effects = infer_effects(&lowered.module, &resolution, &checked.types);
                let errors = if annotation == "compute" {
                    check_compute_constraints(&lowered.module, &effects, &checked.types)
                } else {
                    check_effect_constraints(&lowered.module, &effects)
                };
                for name in ["direct", "transitive"] {
                    for code in required_codes {
                        assert!(
                            errors
                                .iter()
                                .any(|error| error.code == *code && error.message.contains(name)),
                            "{builtin}/{annotation}/{name}/{code}: {errors:?}"
                        );
                    }
                }
                assert!(
                    errors
                        .iter()
                        .all(|error| !matches!(error.code, "J0601" | "J0612" | "J0623")),
                    "safe FS calls cannot become unknown FFI: {errors:?}"
                );
            }
        }
    }

    #[test]
    fn postgres_calls_have_conservative_direct_and_transitive_effects() {
        for (builtin, declaration, arguments) in [
            (
                "postgres_connect_start_exact",
                "input: read Slice<UInt8>, timeout: UInt32, output: write Slice<UInt8>",
                "input, timeout, output",
            ),
            ("postgres_connect_poll", "handle: UInt64", "handle"),
            (
                "postgres_query_start_exact",
                "handle: UInt64, input: read Slice<UInt8>, params: read Slice<UInt8>, timeout: UInt32",
                "handle, input, params, timeout",
            ),
            (
                "postgres_query_poll_exact",
                "handle: UInt64, output: write Slice<UInt8>, meta: write Slice<UInt8>",
                "handle, output, meta",
            ),
            (
                "postgres_transaction_start",
                "handle: UInt64, action: UInt8, timeout: UInt32",
                "handle, action, timeout",
            ),
            ("postgres_connection_close", "handle: UInt64", "handle"),
        ] {
            let mut sources = SourceManager::new();
            let id = sources.add("postgres-effects.jdn", format!(
                "module test; fn primitive({declaration}) -> Int32 {{ return {builtin}({arguments}) }} fn wrapper({declaration}) -> Int32 {{ return primitive({arguments}) }}",
            )).expect("source");
            let source = sources.get(id).expect("source");
            let lexed = lex(source);
            let parsed = parse(source, &lexed.tokens);
            assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
            let resolution = resolve(source, &parsed.file);
            assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
            let checked = check_types(source, &parsed.file, &resolution);
            assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
            let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
            assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
            let effects = infer_effects(&lowered.module, &resolution, &checked.types);
            let expected = [
                EffectKind::Read,
                EffectKind::Write,
                EffectKind::Allocate,
                EffectKind::Io,
                EffectKind::Blocking,
            ];
            for name in ["primitive", "wrapper"] {
                let summary = effects
                    .functions
                    .iter()
                    .find(|function| function.name == name)
                    .expect("summary");
                assert_eq!(
                    summary.inferred.iter().collect::<Vec<_>>(),
                    expected,
                    "{builtin}/{name}"
                );
                if name == "primitive" {
                    assert_eq!(
                        summary.direct.iter().collect::<Vec<_>>(),
                        expected,
                        "{builtin}/direct"
                    );
                }
            }
        }
    }

    #[test]
    fn postgres_calls_reject_direct_and_transitive_restricted_effects() {
        for (builtin, declaration, arguments) in [
            (
                "postgres_connect_start_exact",
                "input: read Slice<UInt8>, timeout: UInt32, output: write Slice<UInt8>",
                "input, timeout, output",
            ),
            ("postgres_connect_poll", "handle: UInt64", "handle"),
            (
                "postgres_query_start_exact",
                "handle: UInt64, input: read Slice<UInt8>, params: read Slice<UInt8>, timeout: UInt32",
                "handle, input, params, timeout",
            ),
            (
                "postgres_query_poll_exact",
                "handle: UInt64, output: write Slice<UInt8>, meta: write Slice<UInt8>",
                "handle, output, meta",
            ),
            (
                "postgres_transaction_start",
                "handle: UInt64, action: UInt8, timeout: UInt32",
                "handle, action, timeout",
            ),
            ("postgres_connection_close", "handle: UInt64", "handle"),
        ] {
            for (annotation, required_codes) in [
                ("noalloc", &["J0600"][..]),
                ("realtime", &["J0610", "J0611"][..]),
                ("compute", &["J0620", "J0621", "J0622"][..]),
            ] {
                let mut sources = SourceManager::new();
                let id = sources.add("postgres-constraints.jdn", format!(
                    "module test; fn primitive({declaration}) -> Int32 {{ return {builtin}({arguments}) }} @{annotation} fn direct({declaration}) -> Int32 {{ return {builtin}({arguments}) }} @{annotation} fn transitive({declaration}) -> Int32 {{ return primitive({arguments}) }}",
                )).expect("source");
                let source = sources.get(id).expect("source");
                let lexed = lex(source);
                let parsed = parse(source, &lexed.tokens);
                assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
                let resolution = resolve(source, &parsed.file);
                assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
                let checked = check_types(source, &parsed.file, &resolution);
                assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
                let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
                assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
                let effects = infer_effects(&lowered.module, &resolution, &checked.types);
                let errors = if annotation == "compute" {
                    check_compute_constraints(&lowered.module, &effects, &checked.types)
                } else {
                    check_effect_constraints(&lowered.module, &effects)
                };
                for name in ["direct", "transitive"] {
                    for code in required_codes {
                        assert!(
                            errors
                                .iter()
                                .any(|error| error.code == *code && error.message.contains(name)),
                            "{builtin}/{annotation}/{name}/{code}: {errors:?}"
                        );
                    }
                }
                assert!(
                    errors
                        .iter()
                        .all(|error| !matches!(error.code, "J0601" | "J0612" | "J0623")),
                    "safe PG calls cannot become unknown FFI: {errors:?}"
                );
            }
        }
    }

    #[test]
    fn deferred_io_builtins_remain_conservative_and_blocking() {
        let mut sources = SourceManager::new();
        let id = sources.add("io.jdn", r#"
            fn send(s: UIntSize, b: read Slice<UInt8>) -> UIntSize { return net_tcp_send_all(s, b) }
            fn prefix(s: UIntSize, b: read Slice<UInt8>) -> UIntSize { return net_tcp_send_all_prefix(s, b, s) }
            fn read_file(p: read Slice<UInt8>, n: UIntSize, b: write Slice<UInt8>) -> UIntSize { return file_read_at_path(p, n, n, b) }
            fn save() -> Bool { return app_state_save_atomic_if_revision("tmp", "out", 1u64) }
        "#).unwrap();
        let source = sources.get(id).unwrap();
        let parsed = parse(source, &lex(source).tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        assert_eq!(effects.functions.len(), 4);
        for function in effects.functions {
            for kind in [EffectKind::Io, EffectKind::Blocking, EffectKind::Unsafe] {
                assert!(function.inferred.contains(kind), "{}", function.name);
            }
        }
    }

    #[test]
    fn marks_tcp_builtins_as_io_and_blocking() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "tcp-effects.jdn",
                "module test; fn server() -> UIntSize { return net_tcp_listen(38123u16) }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let server = effects
            .functions
            .iter()
            .find(|function| function.name == "server")
            .expect("server effect summary");
        assert!(server.inferred.contains(EffectKind::Io));
        assert!(server.inferred.contains(EffectKind::Blocking));
    }

    #[test]
    fn marks_http_session_as_io_and_blocking() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "http-session-effects.jdn",
                "module test; fn server() -> Bool { let listener: UIntSize = net_tcp_listen(38125u16); let session: UIntSize = http_session_open(listener, 2u32, 1024u32, 1024u32); let chunked_session: UIntSize = http_session_open_chunked(listener, 2u32, 1024u32, 1024u32); let tls_session: UIntSize = http_session_open_tls(listener, 2u32, 1024u32, 1024u32, \"cert.pem\", \"key.pem\"); let tls_chunked_session: UIntSize = http_session_open_tls_chunked(listener, 2u32, 1024u32, 1024u32, \"cert.pem\", \"key.pem\"); let _state: UInt32 = http_session_step(session, 1u32); let closed: Bool = http_session_close(session); let chunked_closed: Bool = http_session_close(chunked_session); let tls_closed: Bool = http_session_close(tls_session); let tls_chunked_closed: Bool = http_session_close(tls_chunked_session); return closed && chunked_closed && tls_closed && tls_chunked_closed }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let server = effects
            .functions
            .iter()
            .find(|function| function.name == "server")
            .expect("server effect summary");
        assert!(server.inferred.contains(EffectKind::Io));
        assert!(server.inferred.contains(EffectKind::Blocking));
    }

    #[test]
    fn marks_net_reactor_as_io_and_blocking() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "reactor-effects.jdn",
                "module test; fn server() -> Int32 { let listener: UIntSize = net_tcp_listen(38129u16); let reactor: UIntSize = net_reactor_open(4u32, 4u32); let watched: Bool = net_reactor_watch(reactor, listener, 1u32, 7usize); let count: UInt32 = net_reactor_poll(reactor, 1u32); let flags: UInt32 = net_reactor_event_flags(reactor, 0u32); let closed: Bool = net_reactor_close(reactor); if watched && closed { return (count + flags) as Int32 } return 0 }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let server = effects
            .functions
            .iter()
            .find(|function| function.name == "server")
            .expect("server effect summary");
        assert!(server.inferred.contains(EffectKind::Io));
        assert!(server.inferred.contains(EffectKind::Blocking));
    }

    #[test]
    fn marks_net_reactor_operations_as_io_and_blocking() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "reactor-operation-effects.jdn",
                "module test; fn server() -> Int32 { let listener: UIntSize = net_tcp_listen(38130u16); let reactor: UIntSize = net_reactor_open(4u32, 8u32); let accept_operation: UIntSize = net_reactor_submit_accept(reactor, listener, 10usize); let connect_operation: UIntSize = net_reactor_submit_connect(reactor, \"127.0.0.1\", 38130u16, 11usize); let receive_operation: UIntSize = net_reactor_submit_receive(reactor, listener, 12usize); let send_operation: UIntSize = net_reactor_submit_send(reactor, listener, 13usize); let cancelled: Bool = net_reactor_cancel(reactor, accept_operation); let event_operation: UIntSize = net_reactor_event_operation(reactor, 0u32); let closed: Bool = net_reactor_close(reactor); if cancelled && closed { return (connect_operation + receive_operation + send_operation + event_operation) as Int32 } return 0 }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let server = effects
            .functions
            .iter()
            .find(|function| function.name == "server")
            .expect("server effect summary");
        assert!(server.inferred.contains(EffectKind::Io));
        assert!(server.inferred.contains(EffectKind::Blocking));
    }

    #[test]
    fn marks_native_tls_as_io_and_blocking() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "tls-effects.jdn",
                "module test; fn client() -> Bool { let socket: UIntSize = net_tcp_connect_dns(\"localhost\", 38127u16); let tls: UIntSize = net_tls_open_client(socket, \"localhost\", false); let server_tls: UIntSize = net_tls_open_server(socket, \"cert.pem\", \"key.pem\"); let _step: UInt32 = net_tls_step(tls, 1000u32); let closed: Bool = net_tls_close(tls); let server_closed: Bool = net_tls_close(server_tls); return closed && server_closed }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let client = effects
            .functions
            .iter()
            .find(|function| function.name == "client")
            .expect("client effect summary");
        assert!(client.inferred.contains(EffectKind::Io));
        assert!(client.inferred.contains(EffectKind::Blocking));
    }

    #[test]
    fn marks_app_list_persistence_as_io_and_blocking() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "app-list-effects.jdn",
                "module test; fn persist() -> Bool { let saved: Bool = app_list_save_atomic(0, \"target/list.tmp\", \"target/list.json\"); let list_csv: Bool = app_list_export_csv_file_durable(0, \"target/list.csv\", \"target/list.csv.tmp\"); let list_csv_guarded: Bool = app_list_export_csv_file_durable_if_revision(0, \"target/list.csv\", \"target/list.csv.tmp\", 0u64); let list_json_guarded: Bool = app_list_export_json_file_durable_if_revision(0, \"target/list.json\", \"target/list.json.tmp\", 0u64); let table_csv: Bool = app_table_export_csv_file_durable(0, \"target/table.csv\", \"target/table.csv.tmp\"); let table_csv_guarded: Bool = app_table_export_csv_file_durable_if_revision(0, \"target/table.csv\", \"target/table.csv.tmp\", 0u64); let table_json_guarded: Bool = app_table_export_json_file_durable_if_revision(0, \"target/table.json\", \"target/table.json.tmp\", 0u64); let list_import: Bool = app_list_import_json_file_if_revision(0, \"target/list.json\", 0u64); let list_csv_import: Bool = app_list_import_csv_file_if_revision(0, \"target/list.csv\", 0u64); let table_import: Bool = app_table_import_json_file_if_revision(0, \"target/table.json\", 0u64); let durable: Bool = app_data_tx_commit_durable_if_revision(\"target/data.tmp\", \"target/data.json\", \"target/data.lock\", 0u64); let retry: Bool = app_data_tx_commit_durable_retry(\"target/data.retry.tmp\", \"target/data.retry.json\", \"target/data.retry.lock\", 3usize, 20usize); let retry_revision: Bool = app_data_tx_commit_durable_retry_if_revision(\"target/data.retry-revision.tmp\", \"target/data.retry-revision.json\", \"target/data.retry-revision.lock\", 0u64, 3usize, 20usize); return saved && list_csv && list_csv_guarded && list_json_guarded && table_csv && table_csv_guarded && table_json_guarded && list_import && list_csv_import && table_import && durable && retry && retry_revision }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let persist = effects
            .functions
            .iter()
            .find(|function| function.name == "persist")
            .expect("persist effect summary");
        assert!(persist.inferred.contains(EffectKind::Io));
        assert!(persist.inferred.contains(EffectKind::Blocking));
    }

    #[test]
    fn marks_file_and_directory_runtime_as_io_and_blocking() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "file-directory-effects.jdn",
                "module test; fn persist() -> Bool { var output: [UInt8; 4] = [0u8, 0u8, 0u8, 0u8]; var path: [UInt8; 4] = [116u8, 101u8, 115u8, 116u8]; var target: [UInt8; 6] = [116u8, 97u8, 114u8, 103u8, 101u8, 116u8]; file_read_at(\"target/source\", 0usize, output); let modified: UInt64 = file_mtime_unix_nanos_path(path, 4usize); let prefix_written: UIntSize = file_write_prefix_path(path, 4usize, output, 4usize); let flushed: Bool = file_flush_path(path, 4usize); let replaced: Bool = file_replace_atomic_paths(path, 4usize, target, 6usize); file_write_at(\"target/source\", 0usize, output); file_copy(\"target/source\", \"target/target\"); let lock: UIntSize = file_lock(\"target/cache.lock\"); let path_lock: UIntSize = file_lock_path(path, 4usize); let retry_lock: UIntSize = file_lock_path_retry(path, 4usize, 2usize, 1usize); let path_unlocked: Bool = file_unlock(path_lock); let retry_unlocked: Bool = file_unlock(retry_lock); let unlocked: Bool = file_unlock(lock); directory_create(\"target/cache\"); if modified == 0u64 || prefix_written != 4usize || !flushed || !replaced || !path_unlocked || !retry_unlocked { return false } directory_flush(\"target/cache\") }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let persist = effects
            .functions
            .iter()
            .find(|function| function.name == "persist")
            .expect("file/directory effect summary");
        assert!(persist.inferred.contains(EffectKind::Io));
        assert!(persist.inferred.contains(EffectKind::Blocking));
        assert!(!persist.inferred.contains(EffectKind::Unsafe));
    }

    #[test]
    fn bounded_app_table_csv_export_is_nonblocking_for_noalloc_and_realtime() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "app-table-csv-effects.jdn",
                "module test; @noalloc @realtime fn probe(output: write Slice<UInt8>) { app_table_export_csv(0, output) }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let errors = check_effect_constraints(&lowered.module, &effects);
        assert!(errors.is_empty(), "{:?}", errors);
        let probe = effects
            .functions
            .iter()
            .find(|function| function.name == "probe")
            .expect("CSV export effect summary");
        assert!(probe.inferred.contains(EffectKind::Write));
        assert!(!probe.inferred.contains(EffectKind::Allocate));
        assert!(!probe.inferred.contains(EffectKind::Blocking));
        assert!(!probe.inferred.contains(EffectKind::Unsafe));
    }

    #[test]
    fn bounded_app_table_csv_import_is_nonblocking_for_noalloc_and_realtime() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "app-table-csv-import-effects.jdn",
                "module test; @noalloc @realtime fn probe(input: read Slice<UInt8>, length: UIntSize) { app_table_import_csv(0, input, length); app_table_import_csv_if_revision(0, input, length, 0u64) }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let errors = check_effect_constraints(&lowered.module, &effects);
        assert!(errors.is_empty(), "{:?}", errors);
        let probe = effects
            .functions
            .iter()
            .find(|function| function.name == "probe")
            .expect("CSV import effect summary");
        assert!(probe.inferred.contains(EffectKind::Read));
        assert!(probe.inferred.contains(EffectKind::Write));
        assert!(!probe.inferred.contains(EffectKind::Allocate));
        assert!(!probe.inferred.contains(EffectKind::Blocking));
        assert!(!probe.inferred.contains(EffectKind::Unsafe));
    }

    #[test]
    fn vector2_and_vector3_intrinsics_are_pure_for_noalloc() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "vector-effects.jdn",
                "module test; @noalloc fn probe(values: write Slice<Float32>, index: UIntSize, delta: Float32) { let pair: Float2 = vector_load2(values, index); let triple: Float3 = vector_load3(values, index); vector_store2(values, index, pair + vector_splat2(delta)); vector_store3(values, index, triple + vector_splat3(delta)) }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let errors = check_effect_constraints(&lowered.module, &effects);
        assert!(errors.is_empty(), "{:?}", errors);
        let probe = effects
            .functions
            .iter()
            .find(|function| function.name == "probe")
            .expect("probe effect summary");
        assert!(!probe.inferred.contains(EffectKind::Allocate));
        assert!(!probe.inferred.contains(EffectKind::Unsafe));
    }

    #[test]
    fn bounded_scheduler_is_nonblocking_for_noalloc_and_realtime() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "scheduler-effects.jdn",
                "module test; @noalloc @realtime fn probe(now: Int64, output: write Slice<Int32>, length: write Slice<UIntSize>, next_due: write Slice<Int64>, has_due: write Slice<Bool>, snapshot: write Slice<UInt8>, snapshot_length: write Slice<UIntSize>, input: read Slice<UInt8>) { app_scheduler_set(7, now, 60u64); app_scheduler_poll(now, output); app_scheduler_poll_exact(now, output, length); app_scheduler_next_due_exact(next_due, has_due); app_scheduler_write_exact(snapshot, snapshot_length); app_scheduler_load_exact(input, 0usize); app_scheduler_cancel(7) }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let errors = check_effect_constraints(&lowered.module, &effects);
        assert!(errors.is_empty(), "{:?}", errors);
        let probe = effects
            .functions
            .iter()
            .find(|function| function.name == "probe")
            .expect("scheduler effect summary");
        assert!(probe.inferred.contains(EffectKind::Write));
        assert!(!probe.inferred.contains(EffectKind::Allocate));
        assert!(!probe.inferred.contains(EffectKind::Blocking));
        assert!(!probe.inferred.contains(EffectKind::Unsafe));
    }

    #[test]
    fn bounded_ui_event_queue_is_nonblocking_for_noalloc_and_realtime() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "ui-event-queue-effects.jdn",
                "module test; @noalloc @realtime fn probe(output: write Slice<Int32>, length: write Slice<UIntSize>) { ui_event_queue_clear(); ui_event_queue_count(); ui_event_queue_capacity(); ui_event_queue_dropped(); ui_event_queue_peek_exact(output, length); ui_event_queue_poll_exact(output, length); ui_event_queue_poll_batch_exact(output, 1usize, length) }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let errors = check_effect_constraints(&lowered.module, &effects);
        assert!(errors.is_empty(), "{:?}", errors);
        let probe = effects
            .functions
            .iter()
            .find(|function| function.name == "probe")
            .expect("event queue effect summary");
        assert!(probe.inferred.contains(EffectKind::Write));
        assert!(!probe.inferred.contains(EffectKind::Allocate));
        assert!(!probe.inferred.contains(EffectKind::Blocking));
        assert!(!probe.inferred.contains(EffectKind::Unsafe));
    }

    #[test]
    fn bounded_app_data_snapshot_sizing_is_nonblocking_for_noalloc_and_realtime() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "app-data-snapshot-length-effects.jdn",
                "module test; @noalloc @realtime fn probe(revision: UInt64) -> UIntSize { let current: UIntSize = app_data_snapshot_length(); let guarded: UIntSize = app_data_snapshot_length_if_revision(revision); return current + guarded }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let errors = check_effect_constraints(&lowered.module, &effects);
        assert!(errors.is_empty(), "{:?}", errors);
        let probe = effects
            .functions
            .iter()
            .find(|function| function.name == "probe")
            .expect("app-data snapshot sizing effect summary");
        assert!(probe.inferred.contains(EffectKind::Write));
        assert!(!probe.inferred.contains(EffectKind::Allocate));
        assert!(!probe.inferred.contains(EffectKind::Blocking));
        assert!(!probe.inferred.contains(EffectKind::Unsafe));
    }

    #[test]
    fn bounded_http_router_is_nonblocking_for_noalloc_and_realtime() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "http-router-effects.jdn",
                "module test; @noalloc @realtime fn probe(input: read Slice<UInt8>, output: write Slice<UInt8>) { http_router_clear(); http_router_add(\"GET\", \"/\", 200u16, \"text/plain\", input); http_router_add_exact(\"GET\", \"/exact\", 200u16, \"text/plain\", input, 1usize); http_router_add_prefix(\"GET\", \"/api/\", 200u16, \"text/plain\", input); http_router_remove(\"GET\", \"/\"); http_router_remove_prefix(\"GET\", \"/api/\"); http_router_respond(input, output); http_router_respond_prefix(input, 1usize, output); http_router_respond_chunked(input, output); http_router_respond_chunked_prefix(input, 1usize, output); http_response_write_ex(200u16, \"text/plain\", input, true, output); http_response_write_prefix_ex(200u16, \"text/plain\", input, 1usize, true, output); http_response_write_chunked_header(200u16, \"text/plain\", output); http_response_write_chunk(input, true, output); http_response_write_chunk_prefix(input, 1usize, true, output); http_request_keep_alive(input); http_response_status(input); http_response_status_prefix(input, 1usize); http_response_header(input, \"Content-Type\", output); http_response_header_prefix(input, 1usize, \"Content-Type\", output); http_response_body(input, output); http_response_body_prefix(input, 1usize, output); http_router_count() }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let errors = check_effect_constraints(&lowered.module, &effects);
        assert!(errors.is_empty(), "{:?}", errors);
        let probe = effects
            .functions
            .iter()
            .find(|function| function.name == "probe")
            .expect("HTTP router effect summary");
        assert!(probe.inferred.contains(EffectKind::Write));
        assert!(!probe.inferred.contains(EffectKind::Allocate));
        assert!(!probe.inferred.contains(EffectKind::Blocking));
        assert!(!probe.inferred.contains(EffectKind::Unsafe));
    }

    #[test]
    fn rejects_direct_and_transitive_allocation_in_noalloc_functions() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "noalloc.jdn",
                "module test; fn allocate() { region frame { let values: Buffer<Int32> = frame.allocate(4) } } @noalloc fn direct() { region frame { let values: Buffer<Int32> = frame.allocate(4) } } @noalloc fn transitive() { allocate() } @noalloc fn pure(value: Int32) { print(value) }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let errors = check_effect_constraints(&lowered.module, &effects);
        assert_eq!(
            errors.iter().filter(|error| error.code == "J0600").count(),
            2
        );
        assert!(!errors.iter().any(|error| error.message.contains("pure")));
    }

    #[test]
    fn enforces_realtime_allocation_blocking_and_panic_policy() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "realtime.jdn",
                "module test; @realtime fn pure(value: Int32) -> Int32 { return value + value } @realtime fn allocation() { region frame { let values: Buffer<Int32> = frame.allocate(4) } } @realtime fn output(value: Int32) { print(value) } @realtime fn risky(value: Int32) { assert_eq(value, value) }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let errors = check_effect_constraints(&lowered.module, &effects);
        for code in ["J0610", "J0611", "J0613"] {
            assert!(errors.iter().any(|error| error.code == code), "{code}");
        }
        assert!(!errors.iter().any(|error| error.message.contains("pure")));
    }

    #[test]
    fn checks_compute_effects_and_signature_types() {
        let mut sources = SourceManager::new();
        let id = sources
            .add(
                "compute.jdn",
                "module test; @compute fn valid(value: Int32) -> Int32 { return value + value } @compute fn allocation() { region frame { let values: Buffer<Int32> = frame.allocate(4) } } @compute fn output(value: Int32) { print(value) } @compute fn text(value: String) {} @compute fn risky(data: read Buffer<Int32>) -> Int32 { return data[0] }",
            )
            .expect("source");
        let source = sources.get(id).expect("source");
        let lexed = lex(source);
        let parsed = parse(source, &lexed.tokens);
        assert!(!parsed.has_errors(), "{:?}", parsed.diagnostics);
        let resolution = resolve(source, &parsed.file);
        assert!(!resolution.has_errors(), "{:?}", resolution.diagnostics);
        let checked = check_types(source, &parsed.file, &resolution);
        assert!(!checked.has_errors(), "{:?}", checked.diagnostics);
        let lowered = lower_hir(source, &parsed.file, &resolution, &checked);
        assert!(lowered.diagnostics.is_empty(), "{:?}", lowered.diagnostics);
        let effects = infer_effects(&lowered.module, &resolution, &checked.types);
        let errors = check_compute_constraints(&lowered.module, &effects, &checked.types);
        for code in ["J0620", "J0621", "J0622", "J0624", "J0625"] {
            assert!(errors.iter().any(|error| error.code == code), "{code}");
        }
        assert!(!errors.iter().any(|error| error.message.contains("valid")));
    }
}
