# 人工／规则水库调度 API（v0.2.0）

仍使用 `POST /simulations`。完整可提交请求：[人工](../examples/requests/simulations.manual.json)、[规则](../examples/requests/simulations.rule.json)。先按README完成日训练和小时训练，生成 `xaj_hourly_demo_v1`，再提交其中一份；所需表均在仓库内，无额外试验配置。

```powershell
curl.exe --fail-with-body -H "Content-Type: application/json" --data-binary "@examples/requests/simulations.manual.json" http://127.0.0.1:8080/simulations
curl.exe --fail-with-body -H "Content-Type: application/json" --data-binary "@examples/requests/simulations.rule.json" http://127.0.0.1:8080/simulations
```

所有示例数据、曲线、门尺寸、泄流关系及规则均为合成演示。服务data_root为仓库根，路径相对data_root；配置目录不自动扫描。通用调度能力不代表任何水库获得专业运行批准。

## 耦合和时间

XAJ降雨/PET→平均入流→人工/规则→H-e-Q水库积分→平均总出流、期末水位/库容。填写dispatch时不提交dataset.outflow_cms、dataset.inflow_cms或reservoir.release_mode。不填dispatch保留原给定出库流程。

模型为日d或原生小时h，time-step省略取模型包值，填写须相同；探索性日参数转小时不接入调度。start/end-time省略取forcing全轴，均为左闭右开。日首次输入含模型要求的pre-start预热；小时首次提供符合包内长度、日界、PET来源和衔接要求的initialization.dataset。预热只驱动流域，水库初H对应模拟起点。state_id与initialization互斥。

## reservoir完整配置

|字段|定义|
|---|---|
|config_id|调用者给定版本标签，不是批准查询键|
|initial_water_level_m|初水位m，首次必填；续算可省略或等于存档|
|water_level_datum|明确共同高程基准；曲线、门槛、条件阈值一致|
|curve_path|CSV/Excel路径或URL，列water_level_m,storage_m3,area_m2；H/S严格增、S/A非负|
|design_flood_level_m|参考水位m，归档，不自动触发规则或钳制水位|
|other_outflow_cms|非所列闸门的其他出口m³/s，可常数/数组/两列表格|
|other_net_volume_m3_per_step|本外部时段净交换m³，正入负出；当前常数|
|other_net_basis|明确净交换来源/假设，不与其他出口重复扣算|
|gates|1–32门，id/width_m/height_m/sill_elevation_m/min_opening_m/max_opening_m|
|discharge_relations|1–256表，id/gate_ids/opening_mode/hydraulic_condition/path|
|discharge_matching|mode:auto, allow_single_gate_sum:false, out_of_range:error|
|limits|min/max_water_level_m、min/max_outflow_cms、on_violation:error|

门尺寸用于检查开度界限，不生成未提供的经验泄流式。允许零关闭或位于最小/最大界内的非零开度；最大≤门高。curve_path及关系path引用的静态CSV/XLSX/XLS读取复用已有组件。

## 单孔／双孔自动匹配

每表Q为gate_ids所列闸门**合计m³/s**，双孔表不乘2。opening_mode:single是一门；equal是指定多门同绝对开度m。当前hydraulic_condition只支持已核实的free_outflow；不支持尾水淹没经验计算。

长表为 `water_level_m,gate_opening_m,outflow_cms`。各轴≥2节点，总网格≤100万；有限Q各轴非递减，允许平台。重复、负数、非单调报错；空白、/、null或缺节点保留缺失，不外推、不跨缺格插值。精确节点不依赖无关缺失角点。

只开gate_1→精确匹配gate_1单孔表；两个指定门同开度→该双孔表；全关→闸门Q=0、其他出口继续。没有相应门组合/不等开度表、或同组合多表均报错，不拆组、不自动叠加。关门零漏流为显式情景，实际漏流须另有资料建模。

## manual

parameters仅含gate_opening_m，必须列全门。每门可用常数、与模拟窗口等长数组、本地CSV/Excel路径或URL。数组不含预热；控制表为time,gate_opening_m，其他出口表为time,other_outflow_cms，时间列也接受datetime。ISO8601含秒及时区，每行与窗口逐项相同，缺时/错时拒绝，不自动补齐。每外部时段开度保持。

## rule

parameters含rules及default_action。规则最多256条、id唯一且不得为default；按数组首条命中，全部未命中执行默认。when支持期初water_level_m及当期预测平均inflow_cms，比较gt/gte/lt/lte，按AND。无时段内重触发、回差、记忆或优化策略。

action只能含target_outflow_cms（全库时段均值，包含其他出口），或gate_opening_m（列全门，数值常量，不继承）。有任一目标动作时须提供gate_allocation:{gate_ids:[...],mode:equal_opening}和on_unreachable_target:error。指定门同开度，其余关闭。纯开度规则可省略这两项；保留时检查格式/门号，但不要求未使用的分配门组表。

目标反算先对候选恒开度积分整个时段，再匹配均值；选择误差带内最小可行开度。低于不可控出口、能力不足、缺失表、范围外、约束无解或不收敛均报错，不修改目标。启闭速率、离散挡位、设备故障和下游传播未实现。

## 输出、状态及错误

响应同时提供inflow/outflow/water_level/dispatch四CSV路径及series数列：time/time_end、inflow_cms/outflow_cms、water_level_m/storage_m3、target_outflow_cms、各门gate_opening_m、matched_rule_id/matched_relation_id。流量为时段均值，H/S为期末。人工规则id为null，全关关系id为null。water_balance记录期初/末H/S、总水量和最大/累计残差；源文件字节、规范化配置/策略哈希归档。

save_path四项省略/null默认outputs/sim/{model_id}/{类别}/{run_id}.csv，不覆盖已有文件。新增dispatch-1状态绑定模型包、步长、水库、策略、当前完整实现、精确时间及COMMITTED；人工后段指令可变，规则策略必须相同。旧给定出库状态不能直接用作调度状态。v0.1.0原生包/状态兼容仅在固定数值源哈希护栏内允许；不接受其他私有旧实现。

输出先暂存/预检，依次发布CSV、状态和完成标记。失败可能留下部分文件，缺COMMITTED的状态禁止续算；不承诺多文件跨盘原子事务。新增结构未知字段拒绝。422参数/时轴/关系/数值不可行、409模型/状态/文件冲突、500存储错误，error含code/message/field/run_id。

连续方程及全部容差见 [理论映射](dispatch_theory.md)。初始内部步≤300s，最多10次减半，目标容差max(1e−3,1e−6·target)m³/s；内部H/Q约束检查不只看期末。数值容差不是执行机构或工程验收精度。专业状态保持pending，dispatch_validation为limited_numerical_validation；验证范围见 [发布验证](dispatch_validation.md)。
