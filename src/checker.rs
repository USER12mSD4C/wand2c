#![allow(dead_code)]

use crate::ast::*;
use std::collections::{HashMap, HashSet};

pub struct TypeChecker {
    structs: HashMap<String, StructDecl>,
    sections: HashMap<String, SectionDecl>,
    functions: HashMap<String, FuncDecl>,
    typedefs: HashMap<String, DataType>,
    constants: HashSet<String>,
    enums: HashMap<String, Vec<String>>,
    use_os: bool,
}

impl TypeChecker {
    pub fn new() -> Self {
        Self {
            structs: HashMap::new(),
            sections: HashMap::new(),
            functions: HashMap::new(),
            typedefs: HashMap::new(),
            constants: HashSet::new(),
            enums: HashMap::new(),
            use_os: false,
        }
    }

    pub fn populate_symbols(&mut self, program: &Program) {
        self.use_os = program.use_os;
        for s in &program.structs {
            self.structs.insert(s.name.clone(), s.clone());
        }
        for sect in &program.sections {
            self.sections.insert(sect.name.clone(), sect.clone());
        }
        for func in &program.functions {
            self.functions.insert(func.name.clone(), func.clone());
        }
        for (name, dt) in &program.typedefs {
            self.typedefs.insert(name.clone(), dt.clone());
        }
        for c in &program.constants {
            self.constants.insert(c.name.clone());
        }
        for e in &program.enums {
            self.enums.insert(
                e.name.clone(),
                e.values.iter().map(|v| v.name.clone()).collect(),
            );
        }
    }

    pub fn calculate_struct_layout(&self, struct_name: &str) -> Result<(u32, Vec<u32>), String> {
        let mut visiting = Vec::new();
        self.calculate_struct_layout_inner(struct_name, &mut visiting)
    }

    fn calculate_struct_layout_inner(
        &self,
        struct_name: &str,
        visiting: &mut Vec<String>,
    ) -> Result<(u32, Vec<u32>), String> {
        if visiting.iter().any(|n| n == struct_name) {
            return Err(format!("recursive struct type '{}'", struct_name));
        }
        visiting.push(struct_name.to_string());
        let result = self.calculate_struct_layout_body(struct_name, visiting);
        visiting.pop();
        result
    }

    fn calculate_struct_layout_body(
        &self,
        struct_name: &str,
        visiting: &mut Vec<String>,
    ) -> Result<(u32, Vec<u32>), String> {
        let s = self
            .structs
            .get(struct_name)
            .ok_or_else(|| format!("Struct {} not defined", struct_name))?;

        let mut offsets = Vec::new();
        let declared_alignment = if s.alignment > 0 { s.alignment } else { 1 };

        if s.is_union {
            let mut max_size = 0u32;
            let mut max_alignment = declared_alignment;

            for field in &s.fields {
                offsets.push(0);
                let size = self.get_type_size_inner(&field.data_type, visiting)?;
                if size > max_size {
                    max_size = size;
                }

                let mut alignment = if s.is_packed { 1 } else { size };
                if alignment > 8 {
                    alignment = 8;
                }
                if alignment > max_alignment {
                    max_alignment = alignment;
                }
            }

            if max_size % max_alignment != 0 {
                max_size += max_alignment - (max_size % max_alignment);
            }

            return Ok((max_size, offsets));
        }

        let mut current_offset = 0u32;
        let mut max_alignment = declared_alignment;

        for field in &s.fields {
            let size = self.get_type_size_inner(&field.data_type, visiting)?;
            let mut alignment = if s.is_packed { 1 } else { size };
            if alignment > 8 {
                alignment = 8;
            }
            if alignment > max_alignment {
                max_alignment = alignment;
            }

            if current_offset % alignment != 0 {
                current_offset += alignment - (current_offset % alignment);
            }

            offsets.push(current_offset);
            current_offset += size;
        }

        if current_offset % max_alignment != 0 {
            current_offset += max_alignment - (current_offset % max_alignment);
        }

        Ok((current_offset, offsets))
    }

    fn get_type_size(&self, dt: &DataType) -> Result<u32, String> {
        let mut visiting = Vec::new();
        self.get_type_size_inner(dt, &mut visiting)
    }

    fn get_type_size_inner(
        &self,
        dt: &DataType,
        visiting: &mut Vec<String>,
    ) -> Result<u32, String> {
        match dt {
            DataType::U8 | DataType::I8 => Ok(1),
            DataType::U16 | DataType::I16 => Ok(2),
            DataType::U32 | DataType::I32 => Ok(4),
            DataType::U64 | DataType::I64 => Ok(8),
            DataType::F64 => Ok(8),
            DataType::Void => Ok(0),
            DataType::Pointer(_) => Ok(8),
            DataType::Array(elem, count) => {
                let size = self.get_type_size_inner(elem, visiting)?;
                Ok(size * (*count as u32))
            }
            DataType::Typedef(_, underlying) => self.get_type_size_inner(underlying, visiting),
            DataType::Struct(name) => {
                if let Some(alias) = self.typedefs.get(name) {
                    self.get_type_size_inner(alias, visiting)
                } else {
                    let (size, _) = self.calculate_struct_layout_inner(name, visiting)?;
                    Ok(size)
                }
            }
        }
    }
    fn resolve_alias(&self, dt: &DataType) -> DataType {
        match dt {
            DataType::Typedef(_, inner) => self.resolve_alias(inner),
            _ => dt.clone(),
        }
    }

    fn check_extern_value(&self, dt: &DataType, what: &str) -> Result<(), String> {
        match self.resolve_alias(dt) {
            DataType::Pointer(_) | DataType::Void => Ok(()),
            DataType::Array(inner, _) => self.check_extern_value(&inner, what),
            DataType::Struct(name) => {
                if self.structs.get(&name).map_or(false, |s| s.is_extern) {
                    Err(format!(
                        "{} uses extern struct '{}' by value; use {}*",
                        what, name, name
                    ))
                } else {
                    Ok(())
                }
            }
            _ => Ok(()),
        }
    }

    fn type_label(dt: &DataType) -> String {
        match dt {
            DataType::U8 => "u8".into(),
            DataType::U16 => "u16".into(),
            DataType::U32 => "u32".into(),
            DataType::U64 => "u64".into(),
            DataType::I8 => "i8".into(),
            DataType::I16 => "i16".into(),
            DataType::I32 => "i32".into(),
            DataType::I64 => "i64".into(),
            DataType::F64 => "f64".into(),
            DataType::Void => "void".into(),
            DataType::Pointer(inner) => format!("{}*", Self::type_label(inner)),
            DataType::Struct(name) => name.clone(),
            DataType::Array(inner, count) => {
                format!("{}[{}]", Self::type_label(inner), count)
            }
            DataType::Typedef(name, _) => name.clone(),
        }
    }

    fn cast_result_type(op: &str) -> Option<DataType> {
        Some(match op {
            "OpCastU8" => DataType::U8,
            "OpCastU16" => DataType::U16,
            "OpCastU32" => DataType::U32,
            "OpCastU64" => DataType::U64,
            "OpCastI8" => DataType::I8,
            "OpCastI16" => DataType::I16,
            "OpCastI32" => DataType::I32,
            "OpCastI64" => DataType::I64,
            "OpCastF64" => DataType::F64,
            "OpCastInt" => DataType::U64,
            _ => return None,
        })
    }

    fn is_comparison(op: &str) -> bool {
        matches!(
            op,
            "OpEq" | "OpNe" | "OpLt" | "OpLe" | "OpGt" | "OpGe" | "OpAnd" | "OpOr"
        )
    }

    fn infer_expr(
        &self,
        e: &Expr,
        env: &HashMap<String, DataType>,
    ) -> Result<Option<DataType>, String> {
        match e {
            Expr::Number(_) => Ok(Some(DataType::U64)),
            Expr::SignedNumber(_) => Ok(Some(DataType::I64)),
            Expr::StringLit(_) => Ok(Some(DataType::Pointer(Box::new(DataType::U8)))),
            Expr::Variable(name) => {
                if let Some(t) = env.get(name) {
                    return Ok(Some(t.clone()));
                }
                if self.functions.contains_key(name) || self.constants.contains(name) {
                    return Ok(None);
                }
                Err(format!("unknown identifier '{}'", name))
            }
            Expr::AddrOf(name) => {
                if let Some(t) = env.get(name) {
                    return Ok(Some(DataType::Pointer(Box::new(t.clone()))));
                }
                if self.functions.contains_key(name) || self.constants.contains(name) {
                    return Ok(None);
                }
                Err(format!("unknown identifier '{}'", name))
            }
            Expr::AddrOfExpr(inner) => {
                let t = self.infer_expr(inner, env)?;
                Ok(t.map(|t| DataType::Pointer(Box::new(t))))
            }
            Expr::MemberAccess {
                expr,
                member,
                is_arrow,
            } => {
                let Some(base) = self.infer_expr(expr, env)? else {
                    return Ok(None);
                };
                let base = self.resolve_alias(&base);
                let target = if *is_arrow {
                    match base {
                        DataType::Pointer(inner) => self.resolve_alias(&inner),
                        DataType::Struct(_) => base,
                        other => {
                            return Err(format!(
                                "member access '->' requires a struct pointer, found {}",
                                Self::type_label(&other)
                            ))
                        }
                    }
                } else {
                    match base {
                        DataType::Struct(_) => base,
                        _ => return Ok(None),
                    }
                };
                if let DataType::Struct(name) = target {
                    if let Some(st) = self.structs.get(&name) {
                        if st.is_extern {
                            return Err(format!(
                                "extern struct '{}' has no Wand-visible fields; use a C accessor",
                                name
                            ));
                        }
                        if let Some(field) = st.fields.iter().find(|f| f.name == *member) {
                            return Ok(Some(self.resolve_alias(&field.data_type)));
                        }
                    }
                }
                Ok(None)
            }
            Expr::Index { expr, index } => {
                let _ = self.infer_expr(index, env)?;
                let Some(t) = self.infer_expr(expr, env)? else {
                    return Ok(None);
                };
                match self.resolve_alias(&t) {
                    DataType::Array(elem, _) => Ok(Some(self.resolve_alias(&elem))),
                    DataType::Pointer(inner) => Ok(Some(self.resolve_alias(&inner))),
                    _ => Ok(None),
                }
            }
            Expr::SectionAccess { section, variable } => {
                if let Some(values) = self.enums.get(section) {
                    if values.contains(variable) {
                        return Ok(None);
                    }
                    return Err(format!(
                        "unknown value '{}' in enum '{}'",
                        variable, section
                    ));
                }
                if let Some(t) = env.get(&format!("{}:{}", section, variable)) {
                    return Ok(Some(t.clone()));
                }
                Err(format!(
                    "unknown variable '{}' in section '{}'",
                    variable, section
                ))
            }
            Expr::Binary { left, op, right } => {
                let lt = self.infer_expr(left, env)?;
                let rt = self.infer_expr(right, env)?;
                if let Some(cast) = Self::cast_result_type(op) {
                    return Ok(Some(cast));
                }
                if Self::is_comparison(op) {
                    return Ok(Some(DataType::U64));
                }
                Ok(lt.or(rt))
            }
            Expr::Call { name, args } => {
                for (idx, arg) in args.iter().enumerate() {
                    // Type-taking builtins: sizeof(T)/alignof(T) take a
                    // type name (parsed as a variable-like identifier);
                    // offsetof/fieldsof/nameof/versionof take a type and
                    // field names. Those arguments are not value
                    // references and must not be inferred as variables.
                    let type_arg = match name.as_str() {
                        "sizeof" | "alignof" => {
                            idx == 0
                                && matches!(
                                    arg,
                                    Expr::Variable(tn)
                                    if matches!(
                                        tn.as_str(),
                                        "u8" | "u16" | "u32" | "u64" | "i8" | "i16"
                                            | "i32" | "i64" | "f64" | "void"
                                    ) || self.structs.contains_key(tn)
                                        || self.typedefs.contains_key(tn)
                                )
                        }
                        "offsetof" | "fieldsof" | "nameof" | "versionof" => true,
                        _ => false,
                    };
                    if !type_arg {
                        let _ = self.infer_expr(arg, env)?;
                    }
                }
                if let Some(func) = self.functions.get(name) {
                    if let Some(ret) = func.return_types.first() {
                        return Ok(Some(self.resolve_alias(ret)));
                    }
                }
                Ok(match name.as_str() {
                    "sizeof" | "alignof" | "offsetof" => Some(DataType::U64),
                    "printf" => Some(DataType::I32),
                    "atoi" | "strlen" => Some(DataType::U64),
                    "mloc" | "bmloc" | "malloc" => {
                        Some(DataType::Pointer(Box::new(DataType::U8)))
                    }
                    _ => None,
                })
            }
            Expr::FloatLit(_) => Ok(Some(DataType::F64)),
            Expr::ArrayInit(items) => {
                for item in items {
                    let _ = self.infer_expr(item, env)?;
                }
                Ok(None)
            }
            Expr::Null => Ok(Some(DataType::Pointer(Box::new(DataType::Void)))),
        }
    }

    fn verify_type_expr(
        &self,
        e: &Expr,
        env: &HashMap<String, DataType>,
    ) -> Result<(), String> {
        let _ = self.infer_expr(e, env)?;
        Ok(())
    }

    fn verify_type_stmts(
        &self,
        stmts: &[Stmt],
        env: &mut HashMap<String, DataType>,
    ) -> Result<(), String> {
        for stmt in stmts {
            match stmt {
                Stmt::VarDefinition(decl) => {
                    self.check_extern_value(
                        &decl.data_type,
                        &format!("local '{}'", decl.name),
                    )?;
                    if let Some(init) = &decl.initial_value {
                        self.verify_type_expr(init, env)?;
                    }
                    env.insert(decl.name.clone(), self.resolve_alias(&decl.data_type));
                }
                Stmt::Assignment { targets, value } => {
                    for target in targets {
                        self.verify_type_expr(target, env)?;
                    }
                    self.verify_type_expr(value, env)?;
                }
                Stmt::If {
                    cond,
                    then_branch,
                    else_branch,
                } => {
                    self.verify_type_expr(cond, env)?;
                    let mut then_env = env.clone();
                    self.verify_type_stmts(then_branch, &mut then_env)?;
                    if let Some(else_branch) = else_branch {
                        let mut else_env = env.clone();
                        self.verify_type_stmts(else_branch, &mut else_env)?;
                    }
                }
                Stmt::While { cond, body } => {
                    self.verify_type_expr(cond, env)?;
                    let mut body_env = env.clone();
                    self.verify_type_stmts(body, &mut body_env)?;
                }
                Stmt::For {
                    init,
                    cond,
                    post,
                    body,
                } => {
                    if let Some(init) = init {
                        self.verify_type_stmts(std::slice::from_ref(init.as_ref()), env)?;
                    }
                    self.verify_type_expr(cond, env)?;
                    if let Some(post) = post {
                        self.verify_type_stmts(std::slice::from_ref(post.as_ref()), env)?;
                    }
                    let mut body_env = env.clone();
                    self.verify_type_stmts(body, &mut body_env)?;
                }
                Stmt::Jmpto { args, .. } => {
                    self.verify_type_stmts(args, env)?;
                }
                Stmt::Return(values) => {
                    for (_, value) in values {
                        self.verify_type_expr(value, env)?;
                    }
                }
                Stmt::Critical(body) => {
                    let mut body_env = env.clone();
                    self.verify_type_stmts(body, &mut body_env)?;
                }
                Stmt::Nasm(_) => {}
                Stmt::Match {
                    expr,
                    cases,
                    default,
                } => {
                    self.verify_type_expr(expr, env)?;
                    for (case, body) in cases {
                        self.verify_type_expr(case, env)?;
                        let mut body_env = env.clone();
                        self.verify_type_stmts(body, &mut body_env)?;
                    }
                    if let Some(default) = default {
                        let mut body_env = env.clone();
                        self.verify_type_stmts(default, &mut body_env)?;
                    }
                }
                Stmt::Expr(expr) => {
                    self.verify_type_expr(expr, env)?;
                }
                Stmt::Continue | Stmt::Break => {}
            }
        }
        Ok(())
    }

    pub fn verify_types(&self, program: &Program) -> Result<(), String> {
        for st in &program.structs {
            for field in &st.fields {
                self.check_extern_value(
                    &field.data_type,
                    &format!("field '{}.{}'", st.name, field.name),
                )?;
            }
        }
        for func in &program.functions {
            for (dt, name, _) in &func.params {
                self.check_extern_value(dt, &format!("parameter '{}'", name))?;
            }
            for ret in &func.return_types {
                self.check_extern_value(ret, &format!("return of '{}'", func.name))?;
            }
            let Some(body) = &func.body else {
                continue;
            };
            let mut env: HashMap<String, DataType> = HashMap::new();
            for section in &program.sections {
                for var in &section.variables {
                    let ty = self.resolve_alias(&var.data_type);
                    env.insert(var.name.clone(), ty.clone());
                    env.insert(format!("{}:{}", section.name, var.name), ty);
                }
            }
            for var in &program.extern_vars {
                env.insert(var.name.clone(), self.resolve_alias(&var.data_type));
            }
            for (dt, name, _) in &func.params {
                env.insert(name.clone(), self.resolve_alias(dt));
            }
            self.verify_type_stmts(body, &mut env)?;
        }
        Ok(())
    }

    pub fn verify_calls(&self, program: &Program) -> Result<(), String> {
        for func in &program.functions {
            if func.is_irq && self.use_os {
                return Err("irq requires sc.false".to_string());
            }
            if let Some(body) = &func.body {
                self.verify_stmts_calls(body)?;
            }
        }
        self.verify_arities(program)
    }

    /* Return/call arity is part of the ABI: the backend places exactly the
     * values present in `return(...)`, so a missing value leaves a stale
     * register. `jmpto` blocks are skipped because their `return(var)`
     * entries name continuation results, not function returns. */
    pub fn verify_arities(&self, program: &Program) -> Result<(), String> {
        for func in &program.functions {
            if let Some(body) = &func.body {
                self.verify_arity_stmts(body, func)?;
            }
        }
        Ok(())
    }

    fn verify_arity_stmts(&self, stmts: &[Stmt], func: &FuncDecl) -> Result<(), String> {
        for stmt in stmts {
            match stmt {
                Stmt::VarDefinition(decl) => {
                    if let Some(init) = &decl.initial_value {
                        self.verify_arity_expr(init)?;
                    }
                }
                Stmt::Assignment { targets, value } => {
                    for target in targets {
                        self.verify_arity_expr(target)?;
                    }
                    self.verify_arity_expr(value)?;
                }
                Stmt::If {
                    cond,
                    then_branch,
                    else_branch,
                } => {
                    self.verify_arity_expr(cond)?;
                    self.verify_arity_stmts(then_branch, func)?;
                    if let Some(else_b) = else_branch {
                        self.verify_arity_stmts(else_b, func)?;
                    }
                }
                Stmt::While { cond, body } => {
                    self.verify_arity_expr(cond)?;
                    self.verify_arity_stmts(body, func)?;
                }
                Stmt::For {
                    init,
                    cond,
                    post,
                    body,
                } => {
                    if let Some(i) = init {
                        self.verify_arity_stmts(std::slice::from_ref(i.as_ref()), func)?;
                    }
                    self.verify_arity_expr(cond)?;
                    if let Some(p) = post {
                        self.verify_arity_stmts(std::slice::from_ref(p), func)?;
                    }
                    self.verify_arity_stmts(body, func)?;
                }
                Stmt::Return(values) => {
                    if !func.return_types.is_empty() && values.len() != func.return_types.len() {
                        return Err(format!(
                            "function '{}' declares {} return value(s) but returns {}",
                            func.name,
                            func.return_types.len(),
                            values.len()
                        ));
                    }
                }
                Stmt::Critical(body) => self.verify_arity_stmts(body, func)?,
                Stmt::Match {
                    expr,
                    cases,
                    default,
                } => {
                    self.verify_arity_expr(expr)?;
                    for (ce, body) in cases {
                        self.verify_arity_expr(ce)?;
                        self.verify_arity_stmts(body, func)?;
                    }
                    if let Some(d) = default {
                        self.verify_arity_stmts(d, func)?;
                    }
                }
                Stmt::Expr(expr) => self.verify_arity_expr(expr)?,
                _ => {}
            }
        }
        Ok(())
    }

    fn verify_arity_expr(&self, expr: &Expr) -> Result<(), String> {
        match expr {
            Expr::Call { name, args } => {
                /* The standard-library formatters are declared with a fixed
                 * set of argument slots but are called with a varying number
                 * of arguments throughout the language's programs. */
                let variadic = name == "printf" || name == "snprintf";
                if let Some(callee) = self.functions.get(name) {
                    if !variadic && args.len() != callee.params.len() {
                        return Err(format!(
                            "call to '{}' passes {} argument(s), expected {}",
                            name,
                            args.len(),
                            callee.params.len()
                        ));
                    }
                }
                for arg in args {
                    self.verify_arity_expr(arg)?;
                }
            }
            Expr::Binary { left, right, .. } => {
                self.verify_arity_expr(left)?;
                self.verify_arity_expr(right)?;
            }
            Expr::Index { expr: base, index } => {
                self.verify_arity_expr(base)?;
                self.verify_arity_expr(index)?;
            }
            Expr::MemberAccess { expr: base, .. } => self.verify_arity_expr(base)?,
            Expr::AddrOfExpr(inner) => self.verify_arity_expr(inner)?,
            Expr::ArrayInit(items) => {
                for item in items {
                    self.verify_arity_expr(item)?;
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn verify_stmts_calls(&self, stmts: &[Stmt]) -> Result<(), String> {
        for stmt in stmts {
            match stmt {
                Stmt::VarDefinition(decl) => {
                    if let Some(ref init) = decl.initial_value {
                        self.verify_expr_calls(init)?;
                    }
                }
                Stmt::Assignment { targets, value } => {
                    for target in targets {
                        self.verify_expr_calls(target)?;
                    }
                    self.verify_expr_calls(value)?;
                }
                Stmt::If {
                    cond,
                    then_branch,
                    else_branch,
                } => {
                    self.verify_expr_calls(cond)?;
                    self.verify_stmts_calls(then_branch)?;
                    if let Some(else_b) = else_branch {
                        self.verify_stmts_calls(else_b)?;
                    }
                }
                Stmt::While { cond, body } => {
                    self.verify_expr_calls(cond)?;
                    self.verify_stmts_calls(body)?;
                }
                Stmt::For {
                    init,
                    cond,
                    post,
                    body,
                } => {
                    if let Some(i) = init {
                        self.verify_stmts_calls(&[*i.clone()])?;
                    }
                    self.verify_expr_calls(cond)?;
                    if let Some(p) = post {
                        self.verify_stmts_calls(&[*p.clone()])?;
                    }
                    self.verify_stmts_calls(body)?;
                }
                Stmt::Return(values) => {
                    for (_, expr) in values {
                        self.verify_expr_calls(expr)?;
                    }
                }
                Stmt::Jmpto { args, .. } => {
                    self.verify_stmts_calls(args)?;
                }
                Stmt::Critical(body) => {
                    if self.use_os {
                        return Err("critical requires sc.false".to_string());
                    }
                    self.verify_stmts_calls(body)?;
                }
                Stmt::Expr(expr) => {
                    self.verify_expr_calls(expr)?;
                }
                Stmt::Match {
                    expr,
                    cases,
                    default,
                } => {
                    self.verify_expr_calls(expr)?;
                    for (ce, body) in cases {
                        self.verify_expr_calls(ce)?;
                        self.verify_stmts_calls(body)?;
                    }
                    if let Some(d) = default {
                        self.verify_stmts_calls(d)?;
                    }
                }
                _ => {}
            }
        }
        Ok(())
    }

    fn verify_expr_calls(&self, expr: &Expr) -> Result<(), String> {
        match expr {
            Expr::Call { name, args } => {
                let builtins = [
                    "syscall0",
                    "syscall1",
                    "syscall2",
                    "syscall3",
                    "syscall4",
                    "syscall5",
                    "syscall6",
                    "inb",
                    "outb",
                    "inw",
                    "outw",
                    "inl",
                    "outl",
                    "sizeof",
                    "alignof",
                    "offsetof",
                    "versionof",
                    "fieldsof",
                    "nameof",
                    "atomic_load",
                    "atomic_store",
                    "atomic_add",
                    "atomic_sub",
                    "atomic_inc",
                    "atomic_dec",
                    "atomic_swap",
                    "atomic_cas",
                    "memory_barrier",
                    "compiler_barrier",
                    "mem_load_u8",
                    "mem_load_u16",
                    "mem_load_u32",
                    "mem_load_u64",
                    "mem_load_i8",
                    "mem_load_i16",
                    "mem_load_i32",
                    "mem_load_i64",
                    "mem_store_u8",
                    "mem_store_u16",
                    "mem_store_u32",
                    "mem_store_u64",
                    "mem_store_i8",
                    "mem_store_i16",
                    "mem_store_i32",
                    "mem_store_i64",
                    "volatile_load_u8",
                    "volatile_load_u16",
                    "volatile_load_u32",
                    "volatile_load_u64",
                    "volatile_load_i8",
                    "volatile_load_i16",
                    "volatile_load_i32",
                    "volatile_load_i64",
                    "volatile_store_u8",
                    "volatile_store_u16",
                    "volatile_store_u32",
                    "volatile_store_u64",
                    "volatile_store_i8",
                    "volatile_store_i16",
                    "volatile_store_i32",
                    "volatile_store_i64",
                    "jmpto",
                ];

                let hosted_only = [
                    "syscall0", "syscall1", "syscall2", "syscall3", "syscall4", "syscall5",
                    "syscall6",
                ];

                if hosted_only.contains(&name.as_str()) && !self.use_os {
                    return Err(format!("'{}' requires sc.true", name));
                }

                if !builtins.contains(&name.as_str()) && !self.functions.contains_key(name) {
                    return Err(format!("call to undeclared function '{}'", name));
                }
                for arg in args {
                    self.verify_expr_calls(arg)?;
                }
            }
            Expr::Binary { left, right, .. } => {
                self.verify_expr_calls(left)?;
                self.verify_expr_calls(right)?;
            }
            Expr::Index { expr: base, index } => {
                self.verify_expr_calls(base)?;
                self.verify_expr_calls(index)?;
            }
            Expr::MemberAccess { expr: base, .. } => {
                self.verify_expr_calls(base)?;
            }
            Expr::AddrOfExpr(inner) => {
                self.verify_expr_calls(inner)?;
            }
            Expr::ArrayInit(items) => {
                for item in items {
                    self.verify_expr_calls(item)?;
                }
            }
            _ => {}
        }
        Ok(())
    }
}
