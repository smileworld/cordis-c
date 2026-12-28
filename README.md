# cordis-c

`cordis-c` 是 [Cordis](https://github.com/cordiverse/cordis) 核心的 C11 移植，参考实现为 `cordis` v4.0.0-rc.16 的 `packages/core`（Context、Events、Fiber、Component、Service、Reflect、Utils）。

- 纯 C11，无第三方依赖，单线程。
- 公开符号统一使用 `cordis_` 前缀，公开头文件为 `include/cordis/cordis.h`。
- 移植了同步核心语义：上下文与扩展、事件（emit / bail / cascade / once）、Effect 清理、Fiber 生命周期与更新、组件注册与替换、服务与依赖注入、隔离域（isolate）、访问器 / 混入 / 命名空间、拦截元数据（intercept）。
- 不包含 JS 运行时相关能力（Promise / async / generator / 定时器 / 堆栈追踪），详见[与 TypeScript 版的差异](#与-typescript-版的差异)。

## 目录结构

```
include/cordis/cordis.h   公开 API（所有类型与函数）
src/cordis_internal.h     内部结构
src/context.c             值、错误、上下文、扩展 / 隔离 / 拦截、根生命周期
src/events.c              事件注册、发射、bail、cascade、过滤
src/fiber.c               Effect、Fiber 状态机、更新、重启、销毁
src/service.c             服务存储、依赖注入、访问器、混入、命名空间、拦截解析
src/component.c           校验器、组件注册表、registry 事件、replace
tests/test_main.c         自包含测试（只使用公开头文件）
examples/basic.c          完整示例
scripts/build.ps1         Windows + MSVC 构建脚本（库、测试、示例）
CMakeLists.txt / Makefile 其他构建方式
```

## 构建与测试

### Windows（MSVC，已在本仓库验证）

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build.ps1              # Debug：库 + 测试 + 示例
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build.ps1 -NoTests     # 只编译库
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build.ps1 -Configuration Release
```

脚本会定位 Visual Studio 的 `vcvars64.bat`，以 `/std:c11 /W4 /WX` 编译，产物位于 `build\`：

- `build\cordis_tests.exe`：运行测试，输出 `N checks, M failures`，失败时返回非零退出码。
- `build\basic.exe`：示例程序。

也可以直接运行：

```powershell
.\build\cordis_tests.exe
.\build\basic.exe
```

### CMake

```sh
cmake -S . -B build-cmake
cmake --build build-cmake --config Release
ctest --test-dir build-cmake -C Release --output-on-failure
```

选项：`-DCORDIS_BUILD_TESTS=OFF`、`-DCORDIS_BUILD_EXAMPLES=OFF`。

### Make

```sh
make test examples
make clean
```

> 说明：CMake 与 Makefile 按标准 C11 编写，但开发机只有 MSVC，实际验证使用的是 `scripts\build.ps1`。

## 快速开始

```c
#include <cordis/cordis.h>
#include <stdio.h>

typedef struct greeter { const char *greeting; } greeter_t;

static int greeter_apply(cordis_ctx_t *ctx, cordis_value_t config,
    cordis_cleanup_t *out_cleanup, void *userdata) {
    greeter_t *greeter = (greeter_t *)userdata;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    greeter->greeting = config.as.s;
    return cordis_ctx_provide(ctx, "greeter", cordis_ptr(greeter), NULL, NULL, NULL);
}

static int consumer_apply(cordis_ctx_t *ctx, cordis_value_t config,
    cordis_cleanup_t *out_cleanup, void *userdata) {
    cordis_value_t service;
    const greeter_t *greeter;
    (void)config; (void)out_cleanup; (void)userdata;
    if (cordis_ctx_get(ctx, "greeter", &service) != CORDIS_OK)
        return cordis_ctx_fail(ctx, "greeter is not available");
    greeter = (const greeter_t *)service.as.p;
    printf("%s, world!\n", greeter->greeting);
    return 0;
}

int main(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_inject_entry_t inject[1] = { { "greeter", cordis_null() } };
    cordis_component_t provider = { "greeter", greeter_apply, &(greeter_t){ "Hello" },
        cordis_validate_string, NULL, NULL, 0 };
    cordis_component_t consumer = { "consumer", consumer_apply, NULL, NULL, NULL, inject, 1 };
    cordis_fiber_t *p = NULL, *c = NULL;

    cordis_ctx_use(root, &provider, cordis_string("Hello"), &p); /* 提供 greeter 服务 */
    cordis_ctx_use(root, &consumer, cordis_null(), &c);          /* 打印: Hello, world! */
    cordis_fiber_dispose(p);                                     /* 消费者回到 PENDING，missing=greeter */
    cordis_ctx_free(root);
    return 0;
}
```

更完整的示例（更新、事件、Effect、服务撤回）见 [examples/basic.c](examples/basic.c)，运行输出：

```
== cordis-c basic example ==
-- services and dependency injection --
  [consumer] Hello, world!
  provider state=ACTIVE, consumer state=ACTIVE
-- update --
  [update] cascade step 1
  [consumer] cleaned up: world
  [consumer] Hello, world!
  consumer state=ACTIVE
-- events --
  [event] greet (once): Ada
  [event] greet: Ada
  [event] greet: Grace
  [bail] Cordis -> never better
  [bail] stranger -> fine, thanks
-- effects --
  [effect] acquired demo resource
  [effect] released demo resource
  released 1 time(s)
-- service withdrawal --
  [consumer] cleaned up: world
  consumer state=PENDING, missing=greeter
== done ==
```

## API 速览

完整声明见 [include/cordis/cordis.h](include/cordis/cordis.h)。

### 值、错误与清理

| 名称 | 说明 |
| --- | --- |
| `cordis_value_t` | 标签联合：`CORDIS_NULL / BOOL / INT / DOUBLE / STRING / PTR`，构造器 `cordis_null/bool/int/double/string/ptr` |
| `cordis_err_t` | `CORDIS_OK=0`；错误码为负：`INVALID -1`、`NOT_LIVE -2`、`DISPOSED -3`、`VALIDATION -4`、`EVENT -5`、`ACCESS -6`、`CONFLICT -7`、`EFFECT -8`、`CASCADE -9`、`STATE -10`、`NOT_FOUND -11`、`NOMEM -12` |
| `cordis_ctx_error/code/fail` | 读取最近一次错误消息 / 错误码；在处理函数内调用 `cordis_ctx_fail` 设置错误并返回非零 |
| `cordis_cleanup_t`（别名 `cordis_disposer_t`） | `{ fn, data }`；`fn` 返回 `NULL` 表示成功，否则返回错误消息 |
| `cordis_disposer_call/clear`、`cordis_effect_dispose` | 手动执行 / 清空 disposer；`cordis_effect_dispose` 幂等，且 cleanup 报错也会把 effect 从链表摘除 |

### 上下文（Context）

| 名称 | 说明 |
| --- | --- |
| `cordis_ctx_new()` / `cordis_ctx_free(root)` | 创建根上下文（同时创建根 fiber，id 0，状态 `ACTIVE`）/ 释放整个应用的全部内存 |
| `cordis_ctx_root/app/fiber/events/registry_events` | 取根上下文、应用句柄、所属 fiber、事件发射器、注册表事件发射器 |
| `cordis_ctx_extend/extend1` | 派生子上下文并附加自有属性；父上下文不变 |
| `cordis_ctx_isolate(ctx, name, label)` | 派生子上下文并为 `name` 指定隔离域；`label==0` 新建独立域，非 0 加入同一共享域；只影响派生上下文及其后代 |
| `cordis_ctx_intercept(ctx, name, value)` | 派生子上下文并叠加一条拦截元数据；只对该派生上下文及其后代可见 |
| `cordis_ctx_dispose(ctx)` | 重启上下文所属的 fiber：根上下文重启根 fiber（卸载后重新装载，回到 `ACTIVE`）；子上下文等价于对所在 fiber 调用 `cordis_fiber_restart`。销毁子 fiber 请用 `cordis_fiber_dispose` |
| `cordis_ctx_get/set/get_unchecked` | 读取 / 写入属性（服务、访问器、普通值）；`get_unchecked` 跳过访问检查，仅用于反射或诊断 |
| `cordis_ctx_on/once/emit/emit_async/bail/bail_async/cascade` | 事件快捷方法，等价于对 `cordis_ctx_events(ctx)` 操作 |

### 事件（Events）

| 名称 | 说明 |
| --- | --- |
| `cordis_ctx_on/once`、`cordis_events_on/once` | 注册监听器；`cordis_event_options_t { prepend, global, label }`，`label` 仅用于调试 |
| `cordis_events_emit` / `emit_async` | 依次调用监听器；某个监听器失败后继续调用其余监听器，最终返回 `CORDIS_ERR_EVENT`；`*_async` 是同步别名 |
| `cordis_events_bail` / `bail_async` | 第一个非空返回值或第一个失败即停止，结果写入 `out_value` |
| `cordis_events_cascade`、`cordis_event_next` | 瀑布模型；监听器调用 `cordis_event_next(ev)` 把控制权交给下一个监听器，最终到达 `terminal_fn`；同一监听器重复调用 `next` 得到 `CORDIS_ERR_CASCADE` |
| `cordis_events_emit_filtered` | 按 `cordis_event_filter_fn(userdata, listener_ctx)` 过滤监听器后发射 |
| `cordis_event_name/argc/arg/ctx/fail` | 监听器内读取事件名、参数、监听器所属上下文；`cordis_event_fail` 标记本次调用失败 |

### Effect

```c
int cordis_effect(cordis_ctx_t *ctx, cordis_effect_setup_fn setup, void *ud,
    const char *label, cordis_disposer_t *out_disposer);
int cordis_effect_add(cordis_effect_t *effect, cordis_cleanup_t cleanup);
```

- 在活着的 fiber 上创建 effect；`setup` 内通过 `cordis_effect_add` 登记 cleanup，释放时按 LIFO 执行。
- `setup` 失败会自动回滚已登记的 cleanup，并保留原始错误。
- 组件 `apply` 返回的 `out_cleanup` 在 `apply` 成功后才登记，所以它先于 `apply` 期间登记的 effect 执行。
- 手动 `cordis_effect_dispose(&d)` 幂等；cleanup 返回的错误通过 registry 的 `"error"` 事件上报。

### Fiber

状态枚举：`PENDING → VALIDATING → LOADING → ACTIVE → UPDATING → UNLOADING → FAILED → DISPOSED`（`cordis_fiber_state_name` 返回 `"PENDING"` 等名称）。

| 名称 | 说明 |
| --- | --- |
| `cordis_fiber_id/name/state/parent/ctx` | 查询 fiber；根 fiber id 为 0，子 fiber 从 1 递增；名称取最近的组件名，根为 `"root"` |
| `cordis_fiber_is_live/is_ready/is_disposed` | live = `LOADING/ACTIVE/UPDATING`；ready = `ACTIVE/UPDATING` |
| `cordis_fiber_config/raw_config/inject/failure/missing` | 校验后的配置、原始配置、inject 声明、失败消息、缺失依赖（逗号分隔；含 check 返回 false 的服务名） |
| `cordis_fiber_update(fiber, raw_config)` | 更新配置，详见下文 |
| `cordis_fiber_set_inject(fiber, names, count)` | 替换 inject 名称集合（无元数据），详见下文 |
| `cordis_fiber_dispose(fiber)` | 销毁子 fiber；对根 fiber 等价于重启根 |
| `cordis_fiber_restart(fiber)` | 重新校验当前原始配置并重新装载（`FAILED` 状态可借此恢复） |
| `cordis_fiber_signal(fiber)` | 已销毁、`UNLOADING`、`DISPOSED` 或指针为空时返回 `true` |
| `cordis_fiber_task(fiber, task, ud)` | fiber 存活时同步执行 `task(ctx, ud)` 并返回其结果；否则置 `NOT_LIVE` 错误、返回 `CORDIS_ERR_NOT_LIVE`，不执行 `task` |

**更新（`cordis_fiber_update`）**

1. 总是先校验；校验失败返回 `CORDIS_ERR_VALIDATION`，状态与配置均不改变。
2. 活跃 fiber：进入 `UPDATING`，在应用的**全局事件**上触发 `"update"` cascade（用 `cordis_ctx_on(root, "update", ...)` 注册监听器，参数为 `[cordis_int(1)]`）。
   - 默认终端会递增世代并重新装载 fiber（清理旧 effect、再次 `apply`）。
   - 监听器不调用 `cordis_event_next(ev)` 时，更新就地生效：新配置被记录，fiber 回到 `ACTIVE`，不重新装载。
   - 监听器失败（`cordis_event_fail` 或返回错误）会把 fiber 卸载为 `FAILED` 并设置错误。
3. 非活跃或 `FAILED` 的 fiber：清除失败状态并直接装载，不触发 `"update"` 监听器；依赖仍缺失的 `PENDING` fiber 保持 `PENDING`。

**inject 变更（`cordis_fiber_set_inject`）**

- 去掉 inject 名称而绑定未变：直接提交剩余绑定，不重新装载。
- 出现新的或变化的绑定：卸载并重新装载。
- 新依赖缺失：fiber 进入 `PENDING`；原本 `FAILED` 的 fiber 保持 `FAILED`。
- 也可以直接修改 `cordis_inject_entry_t` 元数据，通过 `cordis_ctx_inject` 创建带 inject 的组件 / fiber。

### 组件与注册表

```c
typedef struct cordis_component {
    const char *name;
    cordis_apply_fn apply;          // int apply(ctx, config, out_cleanup, userdata)
    void *userdata;
    cordis_validator_fn validate;   // int validate(raw, &out, errbuf, errcap, validate_ud)
    void *validate_ud;
    const cordis_inject_entry_t *inject;
    size_t inject_count;
} cordis_component_t;
```

- 组件身份键为 `(apply, userdata)`；`cordis_ctx_use` / `cordis_ctx_plugin` 启动一个 fiber，`cordis_ctx_inject` 接受临时 inject 列表与 `apply`（不依赖已注册组件）。
- 初始校验失败时 `cordis_ctx_use` 仍返回 `CORDIS_OK`，fiber 停在 `FAILED`，`cordis_fiber_config` 为 null，`cordis_fiber_failure` 给出原因。
- 当某组件的最后一个 fiber 被销毁时，其运行时注册自动移除。
- 内置校验器：`cordis_validate_int_range`（额外数据 `cordis_int_range_t`）、`cordis_validate_string`、`cordis_validate_pointer`、`cordis_validate_non_null`（都要求原始类型严格匹配，不做默认值填充）。
- `apply` 返回非零表示失败：fiber 进入 `FAILED` 并上报 `"error"`。

**`cordis_registry_replace(ctx, old_component, new_component, &replaced)`**

- 先把 `old_component` 与 `new_component` 都沿别名链解析到具体实现（因此 `new_component` 本身可以是一个旧别名）。
- `old_component` 已注册：把它的全部 fiber 原地迁移到新实现的运行时（复用已存在的目标运行时则不再新建），保持 id 与指针不变；旧键成为指向新实现的别名；随后发出 registry `"replace"` 事件（此时监听器能看到新名称与旧配置，但尚未重新校验）；再用新组件的校验器重新校验各 fiber 的原始配置并逐个递增世代（重载）。校验不通过的 fiber 进入 `FAILED`。
- `old_component` 未注册：只建立 `old → new` 的别名，`replaced` 为 0。别名可以链式转发。
- `replaced` 为迁移的 fiber 数；任何参数为空或 `apply` 为空返回 `CORDIS_ERR_INVALID`。

**注册表事件（`cordis_registry_on(root, event, listener, ud, options, &disposer)`）**

| 事件 | 参数 | 时机 |
| --- | --- | --- |
| `"fiber"` | `[fiber]` | fiber 加入（spawn 后仍为 `PENDING`）以及 dispose 时（已从运行时移除之后） |
| `"status"` | `[fiber, oldStateName]` | 每次状态变化；第二参数是变化前的状态名 |
| `"error"` | `[fiber, message]` | `apply` 失败、cleanup 报错、校验失败、更新监听器失败等 |
| `"replace"` | `[fiber]` | `replace` 迁移 fiber 之后、重新校验之前 |
| `"service"` | `[name, value]` | 服务可用性变化；按 realm 过滤，只有与该服务同域的监听器上下文会收到 |

销毁活跃 fiber 的顺序：从运行时移除 → `"fiber"` 事件（仍是 `ACTIVE`）→ `ACTIVE → UNLOADING → DISPOSED`。销毁 `PENDING` / `FAILED` 的 fiber 只经历 `→ DISPOSED`。

### 服务与依赖注入

| 名称 | 说明 |
| --- | --- |
| `cordis_ctx_provide(ctx, name, value, check, check_ud, &disposer)` | 在当前 fiber 上提供服务；`check(dependent_ctx, value, ud)` 返回 `false` 时该服务对某个依赖者不可用 |
| `cordis_ctx_provide1(ctx, name, value, &disposer)` | 不带动检查的简化版本 |
| `cordis_ctx_accessor(ctx, name, get, set, ud, &disposer)` | 注册访问器属性；`set` 可为空（只读） |
| `cordis_ctx_mixin(ctx, source_service, alias, field_get, field_set, ud, &disposer)` | 把对 `alias` 属性的读写转发到 `source_service` 的服务值上；`field_set` 可为空（只读） |
| `cordis_ctx_namespace(ctx, prefix, &disposer)`、`cordis_namespace_get/set` | 创建命名空间；键访问转发为对 `"prefix:key"` 属性的受检读写，命名空间属性本身返回视图指针 |
| `cordis_ctx_resolve_intercept(_ex)` | 计算拦截元数据合并结果，详见下文 |

语义要点：

- 服务在 fiber 的 `apply` 中用 `cordis_ctx_provide` 提供，归该 fiber 所有；fiber 卸载或 dispose `provide` 返回的 disposer 时撤回。
- 撤回顺序：删除存储项 → 通知依赖者（依赖者先卸载 / 清理）→ 删除提供记录。依赖者在 cleanup 中仍可通过已提交的绑定读取提供者的值。
- 依赖查找从当前 fiber 向上：先看本 fiber 自有且同域的服务；遇到隔离边界不匹配则停止；已提交视图优先，否则按 inject 声明查找；到达根或运行时为空则停止。因此根 fiber 提供的服务对后代 fiber 无需 inject 即可读；兄弟 fiber 的服务必须通过 inject 才能读，否则 `cordis_ctx_get` 返回 `CORDIS_ERR_ACCESS`（`cannot get property "X" without inject`）。
- 依赖者只有在所有 inject 都绑定了 ready 且通过 check 的服务后才离开 `PENDING`。`cordis_fiber_missing` 以逗号分隔列出尚未满足的名称。
- 在提供者自身 fiber 上调用 `cordis_ctx_set(ctx, name, value)` 只更新服务值，不通知依赖者；要让 `PENDING` 的依赖者重新评估，可调用 `cordis_fiber_set_inject` 或重新 `provide` 触发通知。
- 访问器、混入、命名空间都是 effect：dispose 返回的 disposer 即移除对应属性。重名或与已有属性冲突时返回 `CORDIS_ERR_EFFECT`。
- 根上下文内置 `"std"` 访问器：读取时返回 `std` 命名空间视图，不能通过 `cordis_ctx_set` 赋值；`cordis_ctx_dispose(root)` 之后仍然保留。

### 隔离域与拦截

- **隔离域（realm）**：`cordis_ctx_isolate(ctx, name, label)` 为属性 `name` 建立隔离域。`label == 0` 分配全新的域（每次调用都不同）；相同非零 `label` 的调用共享同一个域；不同的 `ctx` 派生出的新域互不可见。没有 isolate 的上下文使用默认域。服务的可见性按 `(name, realm)` 匹配，跨域提供 / 依赖互不影响。
- **拦截元数据**：`cordis_ctx_intercept(ctx, name, value)` 在派生上下文上叠加元数据。`cordis_ctx_resolve_intercept_ex(use_ctx, def_ctx, name, merge, merge_ud, &out)` 的合并顺序：
  1. 若从 `def_ctx` 查找到 `name` 的准入 fiber，其 inject 中该名称的元数据（非空时）最先加入；
  2. 再沿 `use_ctx` 的父链从外到内叠加所有拦截值；
  3. `merge(values, count, ud)` 收到上述数组并返回合并结果；`merge` 为空时返回优先级最高（最内层）的值；没有任何元数据时结果为 null。
- 只在派生上下文（及其后代）上可见，基上下文与兄弟上下文不受影响。

## 与 TypeScript 版的差异

- **无 JS 运行时**：不移植 async / Promise / generator / 定时器 / 堆栈追踪 / 代理对象；`cordis_ctx_emit_async`、`cordis_events_emit_async`、`cordis_ctx_bail_async`、`cordis_events_bail_async` 都是同步别名。
- **单线程、同步派发**：所有监听器、生命周期回调、cleanup 均在调用线程同步执行，库不做加锁；请勿跨线程共享同一个 `cordis_ctx_t`。
- **值模型**：用 `cordis_value_t` 标签联合代替任意 JS 对象；没有隐式类型转换与方法调用，指针值由调用方管理。
- **内存管理**：应用生命周期内部分配由库跟踪并在 `cordis_ctx_free(root)` 时统一释放；已 dispose 的 fiber 在 free 之前仍可查询 id、状态、失败信息等。配置与上下文属性中的字符串会被复制；服务值（包括指针和字符串指针）按原样保存，调用方需保证其生命周期覆盖使用期间。
- **错误报告**：通过返回码 + `cordis_ctx_error` / `cordis_ctx_error_code` 暴露，不使用异常；事件监听器和组件回调通过 `cordis_event_fail` / `cordis_ctx_fail` 或返回非零报告失败。
- **移植范围**：聚焦同步核心（Context、Events、Fiber、Component、Service、Reflect 中与访问器 / 混入 / 隔离 / 拦截相关的部分）；TS 版中依赖 JS 运行时的扩展（如 loader、异步插件加载、热重载的文件监听等）不在本库范围内。
- **新增的 C 侧便利接口**：`cordis_effect` / `cordis_effect_add` / `cordis_effect_dispose` 显式暴露 effect 管理；`cordis_fiber_task` / `cordis_fiber_signal` 把 TS 中基于异步任务与取消信号的模式映射为同步调用。

## 测试

`tests/test_main.c` 是一个只依赖公开头文件的自包含测试程序，当前包含 **762** 项检查，全部通过。覆盖范围：

- 值构造、类型名与错误状态；
- 事件 `emit` / `bail` / `once` / `prepend` / 派发中增删监听器 / global 过滤 / cascade 及重复 `next`；
- Effect 手动释放、LIFO 顺序、setup 失败回滚；
- Fiber 生命周期、嵌套组件、`apply` 失败、根 dispose 重启与 `std` 保留；
- 配置校验、`update` cascade、inject 变更与 `PENDING` / `FAILED` 转换；
- 服务提供、依赖注入、check、撤回顺序、所有权错误、重复提供、受检与不受检读取；
- 访问器、混入、命名空间；
- 拦截元数据合并顺序；
- 隔离域（独立域、嵌套、共享 label、撤回）；
- `replace`：原地迁移、事件、别名转发与链式别名、并入已有运行时、新校验器导致 `FAILED` 后可恢复、inject 变化；
- cleanup 错误通过 registry `"error"` 事件上报；
- `cordis_fiber_task` / `cordis_fiber_signal` 在活跃、`PENDING`、已销毁及根 fiber 上的行为。

## 许可

MIT，见 [LICENSE](LICENSE)。