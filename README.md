# XAJ Hydro Model

当前版本 **v0.2.0**：[v0.1.0 水文基线](https://github.com/losnleger/xaj-hydro-model/releases/tag/v0.1.0) 保留原功能；v0.2.0加入**通用人工／规则水库调度与XAJ耦合**。版本变化见 [CHANGELOG](CHANGELOG.md)，完整调度请求见 [人工](examples/requests/simulations.manual.json)／[规则](examples/requests/simulations.rule.json)，字段、时轴和状态见 [调度API](docs/dispatch.md)。

面向可复用流域的**新安江（XAJ）降雨—径流模型**，采用 Fortran 2008 数值核心、C ABI 和 C++17 HTTP 服务。支持逐日率定/验证、原生逐小时多场率定/验证、模型包与状态保存，以及给定出库、人工开度或参数化规则驱动的水库出流—库容—水位演算。

> 本软件不是开箱即用的专业预报结论。模型参数、面积、日界、蒸散输入、状态和评价数据须由使用者针对流域审核并率定。`examples/` 中的请求和数据仅为合成 API 冒烟/控制示例，不是实测资料、推荐参数或专业验收证据。

## 能力与边界

- XAJ 逐日连续适配核心：三层张力水、蓄满产流、三水源及三支线性汇流；参数/状态/单位见 [`docs/model_notes.md`](docs/model_notes.md)。这是有明确选择和边界的适配版本，不声称逐行复现某一经典实现。
- 蒸散：日尺度可提供 PET，或在配置允许时由完整气温列采用 Oudin/FAO 适配估算；逐小时模型必须提供完整小时 PET，不能直接把日公式按小时调用。
- 率定：DE/rand/1/bin 差分进化；日模型目标使用训练期资料 NSE，小时多事件目标为训练事件时长加权 NSE 的等权平均。验证资料不参与寻优；耗尽评价预算不代表优化收敛。
- 水库：支持给定 `outflow_cms` 回放，以及按人工开度或参数化规则、H-e-Q关系表进行耦合演算。单孔／指定双孔等开度表按实际门组合精确匹配，不自动叠加；目标是时段平均总出流。支持日和原生小时，尚无尾水淹没、启闭速率及现场控制接口。
- API：`POST /train-val` 和 `POST /simulations`；JSON 中每个变量可用数列、服务端本地 CSV/XLS/XLSX 路径或 HTTP(S) 表格 URL。
- C 接口：提供日 XAJ、旧日参数转小时、原生小时及独立调度 ABI；细节见 [`docs/c_api.md`](docs/c_api.md)。原14参数/8状态/10输出保持不变，新增调度头文件独立；ABI尚不承诺任意跨版本兼容。

## 构建与启动

已记录并测试的环境为 WSL Ubuntu 24.04、GNU C/C++/Fortran、CMake 和 Make。Windows 原生可执行文件尚未验证。服务依赖及第三方许可证记录见 [`docs/native_dependencies.md`](docs/native_dependencies.md)、[`docs/licenses/`](docs/licenses/)；项目代码采用 MIT，见 [`LICENSE`](LICENSE)。

需要 CMake 3.24+、GNU Fortran/C/C++ 编译器、Make、Python 3（HTTP 集成测试）以及 libcurl、OpenSSL、libarchive、pugixml、libxls 开发包。CMake 会固定哈希下载 cpp-httplib 与 nlohmann/json。WSL Ubuntu 环境中：

```sh
git clone https://github.com/losnleger/xaj-hydro-model.git
cd xaj-hydro-model
```

依赖安装命令见 [`docs/native_dependencies.md`](docs/native_dependencies.md)。安装完成后在 PowerShell 构建：

```powershell
./build.ps1 -Configuration Debug
```

或在已安装上述原生依赖的 Linux 环境构建：

```sh
cmake -S . -B build -G 'Unix Makefiles' -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
./build/hydro_model --capabilities
```

启动 API（默认仅绑定本机 `127.0.0.1:8080`，数据根目录为仓库目录）：

```powershell
./serve.ps1
```

`build.ps1` 和 `serve.ps1` 默认都使用 Debug。若执行 `./build.ps1 -Configuration Release`，启动时也使用 `./serve.ps1 -Configuration Release`。

Linux 下使用与构建目录对应的程序启动：

```sh
./build/hydro_model --serve --data-root . --config config/service_example.json --host 127.0.0.1 --port 8080
```

服务默认使用 `config/service_example.json`。新流域请从 [`examples/service_template.json`](examples/service_template.json) 复制并审核；可运行的 `service_example.json` 是明确的合成示例配置。真实服务不要直接暴露到公网：当前 HTTP 服务未提供身份认证/TLS；应在自行评估后通过受保护的网络边界部署。

## 请求与数据

### CSV 格式

通用标准列名示例：

```csv
time,precip_mm,pet_mm,inflow_cms,outflow_cms
2025-01-01T00:00:00+08:00,0.0,2.0,0.12,0.10
2025-01-02T00:00:00+08:00,8.5,1.8,0.45,0.12
```

时间必须是带秒且带时区的 ISO 8601，且严格按所选日/小时固定步长连续排列。降雨和 PET 是每个时段的累计 mm，温度是 °C，入流/出流是时段平均 m³/s；模拟水位是时段末 m。所有 forcing 列必须有同一时间轴。也可使用 `dataset.time` 加等长数值数组。服务端路径必须位于 `data_root` 内；远端表格只接受 HTTP(S)。

### 逐日率定与验证

完整可提交请求保存在 [`examples/requests/train-val.daily.json`](examples/requests/train-val.daily.json)。该示例读取一份包含强迫和目标流量的合成 CSV：

```json
{
  "time-step": "d",
  "warmup": true,
  "warmup-time": 2,
  "train-start-time": "2020-01-03T00:00:00+08:00",
  "train-end-time": "2020-02-10T00:00:00+08:00",
  "val-start-time": "2020-02-10T00:00:00+08:00",
  "val-end-time": "2020-02-20T00:00:00+08:00",
  "dataset": {
    "precip_mm": "examples/data/daily_synthetic.csv",
    "pet_mm": "examples/data/daily_synthetic.csv",
    "inflow_cms": "examples/data/daily_synthetic.csv"
  },
  "save_model": {"id": "xaj_daily_demo_v1"}
}
```

```powershell
curl.exe --fail-with-body -H "Content-Type: application/json" `
  --data-binary "@examples/requests/train-val.daily.json" `
  http://127.0.0.1:8080/train-val
```

请求字段要点：`time-step` 为 `d`；`warmup-time` 是日步数；训练/验证时间窗采用左闭右开 `[start,end)`；数据提供 `precip_mm` 与完整 `pet_mm` 或完整 `temp_c`，训练另需 `inflow_cms`；`save_model.id` 必须唯一。若蒸散来源是气温，服务按配置的纬度、固定当地日历及 Oudin/FAO 适配估算 PET。完整输入 CSV 中未处于目标窗口的预热和间隔记录仍须连续。

成功响应含 `model_id`、`metrics`、`optimizer`、`model_path`、`state_id` 和 `series`；只有新安江训练/率定按模型包的范围解释。响应的 `professional_acceptance` 为 `pending`，合成样例不构成验证或验收。数据细节、字段与限制见 [`docs/api.md`](docs/api.md)。

### 模拟

逐日模拟请求保存在 [`examples/requests/simulations.daily.json`](examples/requests/simulations.daily.json)：

```json
{
  "model_id": "xaj_daily_demo_v1",
  "start-time": "2020-02-20T00:00:00+08:00",
  "end-time": "2020-03-01T00:00:00+08:00",
  "dataset": {
    "precip_mm": "examples/data/daily_synthetic.csv",
    "pet_mm": "examples/data/daily_synthetic.csv",
    "outflow_cms": "examples/data/daily_synthetic.csv"
  },
  "reservoir": {
    "initial_water_level_m": 100.0,
    "release_mode": "provided"
  },
  "save_path": {"inflow": null, "water_level": null}
}
```

```powershell
curl.exe --fail-with-body -H "Content-Type: application/json" `
  --data-binary "@examples/requests/simulations.daily.json" `
  http://127.0.0.1:8080/simulations
```

默认模型 ID 与上面的逐日训练示例相同。forcing 文件内含训练前预热、模拟期间强迫及 `outflow_cms`；服务返回入流和水位CSV路径及对应数组。这份请求是给定出库回放；新增dispatch请求改由调度引擎计算出流。

### 原生逐小时多场率定

小时训练仍走 `POST /train-val`，不是另一个 API。完整结构示例在 [`examples/requests/train-val.hourly.json`](examples/requests/train-val.hourly.json)：需要已训练的日模型 `base_model_id`、以小时划分的 `events`（每场指定 `role: train` 或 `val`）、小时降雨/PET/入流目标、每场独立的日尺度 `initialization.dataset`，以及显式 `input_policy`。小时 `warmup-time` 以小时计，须为 24 的整数倍；各事件的日初始化必须精确结束于该事件小时驱动起点。该合成请求引用逐日示例生成的 `xaj_daily_demo_v1`，先运行并成功完成逐日请求。

```json
{
  "time-step": "h",
  "warmup": true,
  "warmup-time": 48,
  "base_model_id": "xaj_daily_demo_v1",
  "tune_parameters": ["CS"],
  "train-start-time": "2020-01-11T00:00:00+08:00",
  "train-end-time": "2020-02-10T00:00:00+08:00",
  "val-start-time": "2020-02-10T00:00:00+08:00",
  "val-end-time": "2020-02-12T00:00:00+08:00",
  "input_policy": {
    "forcing_interval": "start",
    "pet_policy": "provided_synthetic_hourly",
    "daily_start_hour_local": 0,
    "utc_offset_minutes": 480,
    "basis": "synthetic API example only"
  },
  "reservoir": {
    "other_net_volume_m3_per_step": 0,
    "other_net_basis": "explicit synthetic zero exchange"
  },
  "events": [
    {
      "id": "event_train",
      "role": "train",
      "dataset": {
        "precip_mm": "examples/data/event_train_hourly.csv",
        "pet_mm": "examples/data/event_train_hourly.csv",
        "inflow_cms": "examples/data/event_train_hourly.csv"
      },
      "initialization": {
        "dataset": {
          "precip_mm": "examples/data/event_train_daily_init.csv",
          "pet_mm": "examples/data/event_train_daily_init.csv"
        }
      }
    },
    {
      "id": "event_val",
      "role": "val",
      "dataset": {
        "precip_mm": "examples/data/event_val_hourly.csv",
        "pet_mm": "examples/data/event_val_hourly.csv",
        "inflow_cms": "examples/data/event_val_hourly.csv"
      },
      "initialization": {
        "dataset": {
          "precip_mm": "examples/data/event_val_daily_init.csv",
          "pet_mm": "examples/data/event_val_daily_init.csv"
        }
      }
    }
  ],
  "save_model": {"id": "xaj_hourly_demo_v1"}
}
```

运行小时训练后，原生小时模拟请求 [`examples/requests/simulations.hourly.json`](examples/requests/simulations.hourly.json) 为：

```json
{
  "model_id": "xaj_hourly_demo_v1",
  "dataset": {
    "precip_mm": "examples/data/event_val_hourly.csv",
    "pet_mm": "examples/data/event_val_hourly.csv",
    "outflow_cms": "examples/data/event_val_hourly.csv"
  },
  "initialization": {
    "dataset": {
      "precip_mm": "examples/data/event_val_daily_init.csv",
      "pet_mm": "examples/data/event_val_daily_init.csv"
    }
  },
  "reservoir": {"initial_water_level_m": 100.0, "release_mode": "provided"},
  "save_path": {"inflow": null, "water_level": null}
}
```

```powershell
curl.exe --fail-with-body -H "Content-Type: application/json" --data-binary "@examples/requests/train-val.hourly.json" http://127.0.0.1:8080/train-val
curl.exe --fail-with-body -H "Content-Type: application/json" --data-binary "@examples/requests/simulations.hourly.json" http://127.0.0.1:8080/simulations
```

示例小时目标由同一数值核心生成，只验证 API 控制流与参数/状态衔接；不代表独立预测验证。小时模型响应和模型包始终显示专业验收 `pending`。完整规则见 [`docs/api.md`](docs/api.md)。

### 模型与结果文件

`/train-val` 率定只使用训练时间窗目标，验证窗在固定参数后单独评价。默认模型保存在 `outputs/models/{model_id}/`，状态保存在 `outputs/states/`；每个模型 ID 不可覆盖。`/simulations` 默认输出位于 `outputs/sim/{model_id}/`，每次运行生成新结果。可以在 JSON 中用数组替代 CSV 路径，并在 `save_path` 指定输出位置。不要把响应里的模型/状态/结果 ID 当作跨不兼容模型版本可重用。

数组输入结构示例（只是字段格式；完整可提交数组训练请求见 [`train-val.daily.arrays.json`](examples/requests/train-val.daily.arrays.json)）：

```json
{
  "time": ["2025-01-01T00:00:00+08:00", "2025-01-02T00:00:00+08:00"],
  "precip_mm": [0.0, 8.5],
  "pet_mm": [2.0, 1.8],
  "inflow_cms": [0.12, 0.45]
}
```

### Python 示例调用

```python
import json
import urllib.request

with open("examples/requests/train-val.daily.json", encoding="utf-8") as stream:
    request = json.load(stream)

body = json.dumps(request).encode("utf-8")
http_request = urllib.request.Request(
    "http://127.0.0.1:8080/train-val",
    data=body,
    headers={"Content-Type": "application/json"},
    method="POST",
)
with urllib.request.urlopen(http_request, timeout=120) as response:
    result = json.load(response)
print(result["model_id"], result["metrics"])
```

### 人工／规则调度与水文模型耦合

先运行上述日训练和小时训练，再提交完整的 [simulations.manual.json](examples/requests/simulations.manual.json) 或 [simulations.rule.json](examples/requests/simulations.rule.json)。一次请求完成XAJ入流→开度/规则→出流→水位库容，不需要另填离线计划文件。

```powershell
curl.exe --fail-with-body -H "Content-Type: application/json" --data-binary "@examples/requests/simulations.manual.json" http://127.0.0.1:8080/simulations
curl.exe --fail-with-body -H "Content-Type: application/json" --data-binary "@examples/requests/simulations.rule.json" http://127.0.0.1:8080/simulations
```

人工请求的控制部分为：

```json
{
  "dispatch": {
    "type": "manual",
    "parameters": {"gate_opening_m": {"gate_1": 0.5, "gate_2": 0.5}}
  }
}
```

规则请求的控制部分为：

```json
{
  "dispatch": {
    "type": "rule",
    "parameters": {
      "gate_allocation": {"gate_ids": ["gate_1", "gate_2"], "mode": "equal_opening"},
      "on_unreachable_target": "error",
      "rules": [
        {"id": "example_release", "when": {"water_level_m": {"gte": 95.0}}, "action": {"target_outflow_cms": 0.5}}
      ],
      "default_action": {"target_outflow_cms": 0.0}
    }
  }
}
```

以上仅展示控制部分；完整JSON另含model_id、forcing、初始化和完整reservoir（HVA曲线、门尺寸/门号、单孔/双孔关系、基准及约束），已保存在链接文件。开度支持常数、数组或两列CSV/Excel路径/URL；规则条件基于期初水位和当期预测平均入流，按顺序首条命中。

开启dispatch后不填写dataset.outflow_cms或reservoir.release_mode。响应同时保留inflow/outflow/water_level/dispatch四CSV路径与流量、水位、库容、各门开度、命中规则/关系数列及守恒诊断。省略dispatch继续旧流程。公开调度示例的库容曲线与原给定出库示例是两套明确合成配置，不混用几何。

升级：v0.2.0在固定数值源哈希护栏内允许v0.1.0公开模型包及原生小时状态接续，并保留包内容/输入策略/曲线/时间检查。新调度状态是独立dispatch-1，旧给定出库状态不能直接当调度初态。源码及工程门禁说明见 [dispatch_validation.md](docs/dispatch_validation.md)，所有专业状态仍按模型/调度范围解释。

## 科学解释、来源与验证边界

逐日和小时核心是带明确状态与参数语义的 XAJ 适配，不声称与所有原始版本、传统程序或文献实现逐值相同。该适配记录了取舍、状态转移、单位、数值限制和冲突来源，见 [`docs/model_notes.md`](docs/model_notes.md)。方法依据、论文来源及依赖版本见 [`docs/references.md`](docs/references.md)。项目独立实现数值逻辑；数学关系核查参考的 MIT 项目没有移植代码。

仓库不分发业主水文数据、流域专属曲线、洪水事件、内部方案或书籍扫描件；引用和摘要不等于对原始资料的再分发授权。仓库测试包括公式/数值检查和使用纯合成数据的 HTTP 控制测试，不等于任何新流域的专业预测验收。部署前应使用有来源、单位、时间基准和独立性说明的本地观测资料，完成参数率定、留出验证、基准与质量检查。

公开版本的实际构建环境、验证命令、门禁结果和剩余限制见 [`docs/publication_validation.md`](docs/publication_validation.md)。

## 目录

- `src/fortran/`：日 XAJ、小时 XAJ、DE、指标、Oudin 和水库水量平衡数值核心。
- `src/service/`：配置读取、HTTP API、数据解析、训练/验证、模型包、状态接续和结果保存。
- `include/`：Fortran/C ABI 公开头文件。
- `config/`：可运行的合成服务示例配置，不代表具体水库。
- `examples/`：新流域模板、合成 CSV 和可提交 API 请求。
- `tests/`：数值单元、边界、守恒、状态续接和合成 HTTP 集成测试。
- `dataProcessing/`：原生C++标准泄流表质量核查工具；构建后为 `reservoir_table_audit table.csv provenance.json`，不替代原件或批准核验。

## 免责声明

本模型和样例按“现状”提供，无适用于特定水库的水文预报、工程调度或安全适用性保证。水库运行、洪水调度和现场闸门控制须遵循有权部门批准的方案及专业审查；本服务不是现场控制系统。
