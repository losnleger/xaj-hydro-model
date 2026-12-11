# C ABI v0.1开发接口

头文件 `include/hydro_core.h`，库名 `hydro_core`；目前已在Linux GCC13.3实际由C11和C++17调用。Windows、跨编译器及第三方语言绑定尚未验证。`gh_`为通用hydrology接口前缀，不包含流域ID。

## 公共规则

- `gh_abi_version()`当前返回1（开发ABI）。调用者须使用匹配头文件，尚未承诺跨版本兼容。
- C `double` ↔ Fortran `real(c_double)`；`int32_t` ↔ `integer(c_int)`；长度 ↔ `integer(c_size_t)`。构建平台通过实际尺寸测试，不以派生类型裸内存保存状态。
- 全部输入/输出内存由调用者分配。数组连续，输入/输出缓冲区不得相互重叠；函数不保留借用指针，不跨运行库释放内存。
- 固定长度输出必须有下表规定容量，传入更短缓冲区违反C调用约定；可变长输入以显式count给出。空输入/输出指针返回错误，不解引用。
- 成功返回 `GH_OK`；失败返回错误码，输出数值无效。错误文本是ASCII（UTF-8子集）、NUL结束，写入调用方 `error` 缓冲区；容量不足截断，容量0或NULL不写消息，不改变错误码。
- 所有计算函数拒绝非有限输入。没有进程终止、隐式文件读写、全局可变状态或默认水库参数。

新增调度表的Q节点允许NaN作为缺失掩膜，这是有限强迫输入规则之外的明确例外；不允许Inf，不把缺失当零。

## 独立调度 ABI（产品v0.2.0）

头文件 `include/hydro_dispatch.h`，`gh_dispatch_abi_version()`=1，`gh_discharge_table_size()`用于核对结构大小。原水文ABI版本/参数/状态/输出不变。表结构为H/e轴计数和三double指针，Q按 `flows[opening_index*level_count+level_index]` 存储，每开度连续存所有H节点。

`gh_dispatch_lookup`执行有效单元双线性查值；`gh_dispatch_select`输入各门开度、关系int64门位掩膜及mode（1单门、2等开度门组），输出从0开始关系下标，全关为−1；`gh_dispatch_conditions`比较码1/2/3/4=gt/gte/lt/lte，AND输出0/1。

`gh_dispatch_step`输入H(m)/S(m³)、初H、平均Qin/其他出口Q(m³/s)、本步净水量(m³)、dt秒、开度(m)、目标均流(m³/s)、开度上下界及4个limits。target<0表示固定开度；target≥0反算全库平均总出流。limits依次Hmin/Hmax/Qmin/Qmax。dt在(0,86400]，日/小时服务调用分别86400/3600。

result至少11个double：期末H、期末S、平均总Q、平均闸门Q、实际开度、守恒残差m³、内部Hmin、内部Hmax、内部总Qmax、内部总Qmin、子步数；以头文件GH_DISPATCH_*常量为准。step成功才发布结果，错误时输出无效。闭闸可不传表；开门或正目标反算须有效表。数值设置、状态和边界见 [dispatch.md](dispatch.md) 与 [dispatch_theory.md](dispatch_theory.md)。

|函数|输入/输出约定|
|---|---|
|`gh_rng_sequence`|seed在1..2147483646，count在1..10000000；输出count个int32_t状态。|
|`gh_metrics`|count组有限配对；values至少8个double，顺序为NSE、KGE2009、RMSE、MAE、PBIAS、r、alpha、beta；valid_mask至少一个int32_t，第i位对应values[i]是否有定义。|
|`gh_de_minimize`|options、lower/upper/best至少dimensions长度；initial可NULL；result至少一个gh_de_result。通过C回调接入目标函数，context可NULL。|
|`gh_oudin_daily`|年内日序、度纬度、摄氏气温、明确给定的潜热MJ/kg；输出2个double：[Ra(MJ/m²/d),PET(mm/d)]；仅日尺度。|
|`gh_curve_lookup`|至少2个严格递增的axis和values；query在axis范围内；输出1个double，无外推。|
|`gh_reservoir_step`|H(m)、V(m³)、初始H、时段平均入/出库(m³/s)、显式其他净水量(m³)、dt(s)；输出4个double：[初始V,末H,末V,平衡残差m³]。|
|`gh_xaj_runoff`|P/WM/W(mm)、b、imp；输出2个double：[R(mm),补储后的W(mm)]。这是产流子过程，不是完整XAJ或流量输出。|
|`gh_xaj_daily`|逐日连续适配版本；显式n、14参数、面积km²、n个雨量/PET、8初始/期末状态、10*n输出。布局见下节及model_notes.md。|
|`gh_xaj_hourly`|单独include/hydro_hourly.h声明；输入14个日参数并在内部转换为小时系数，雨/PET为每小时mm，Q为小时平均m³/s；其余布局与gh_xaj_daily相同。|
|`gh_xaj_hourly_native`|单独include/hydro_hourly_fitted.h声明；输入14个原生小时参数，KI/KG为小时释放、CS/CI/CG为小时保留，内部不再做日转小时；雨/PET为小时mm、Q为小时平均m³/s，其余8状态/10输出布局相同。|

指标无定义时该位清零、该值NaN；函数仍可成功返回其他已定义指标。常量观测NSE无定义，常量模拟的严格KGE无定义；不添加任意epsilon，不默默剔除NaN。HTTP层未来需要转为null与原因，不能直接输出JSON NaN。

## DE约定

`gh_de_options`字段依次为dimensions、population_size、max_evaluations、seed、mutation_factor、crossover_probability；`gh_de_result`字段依次为evaluations、completed_generations、final_seed、stop_reason、best_cost。`gh_de_options_size`和`gh_de_result_size`可供外部绑定校验布局。

维数1..256，种群4..10000，评价预算至少种群数、最多100000000；这些是开发资源界限，不是水文模型参数限制。`0<F<=2`，`0<=CR<=1`，lower≤upper且有限；lower=upper表示冻结该维。可选initial必须在界内，它替换初始种群第一个个体。

回调签名是 `double objective(int32_t dimensions,const double* parameters,void* context)`；目标越小越好。回调不得抛C++异常穿过Fortran栈，不得修改参数，不得启动依赖非确定性时钟的目标后又声称结果可复现。返回NaN/Inf表示候选不可行，初始种群全不可行会报错。

采用DE/rand/1/bin、deferred代更新、越界维度均匀重采样、单线程PM16807随机数。`stop_reason=1`只代表评价预算耗尽，未宣称收敛。completed_generations只计完整代，部分末代也会评价并保留较优候选。

完整模型目标函数、候选参数自己的预热、训练/验证时间窗、状态和保存模型包由已实现的C++ API控制层处理；通用DE不会替调用者选择观测或划分时段。小时多场时长加权目标与状态/单位契约见 [model_notes.md](model_notes.md) 和 [api.md](api.md)。

## 连续逐日XAJ

`gh_xaj_daily`仅计算24小时时段。参数顺序为`K,B,IM,UM,LM,DM,C,SM,EX,KI,KG,CS,CI,CG`；状态顺序为`WU,WL,WD,F,FR,XS,XI,XG`。各项定义、约束、来源及适配见 [model_notes.md](model_notes.md)，不能将旧产流子过程的全流域WM直接当作新接口透水区WM。

C输出`outputs[day*10+field]`，field顺序：`Q_cms,E_mm,R_mm,RS_mm,RI_mm,RG_mm,area_overflow_mm,tension_residual_mm,source_residual_mm,total_residual_mm`。Fortran内部形状为`(10,n)`，两者内存布局一致。传入`parameter_count=14,state_count=8,output_count=10*n`；n为1..1000000。输入/输出缓冲区不得重叠。

核心没有隐式初始化、预热、日历或路径。调用方传入连续驱动；成功后将8个期末状态用于紧接下一段。每次错误时输出整体无效，消息包含失败日的从0开始索引。模型、参数、步长和状态布局不匹配时不得接续。当前内部验证脚本已通过ctypes调用Linux共享库，但Python不是生产服务依赖。

## 日参数逐时适配

新增gh_xaj_hourly的签名与gh_xaj_daily相同，输入参数始终为日语义，不要预先转换后再调用。八状态为库存/面积比例，切换时间尺度不除24。该入口联合转换KI/KG并保留比值，将CS/CI/CG取24次方根，复用日单步的守恒代数，只将Q按3600秒换算；详见 [model_notes.md](model_notes.md)。若小时保留系数双精度舍入为1或释放率下溢为0，明确返回GH_OUT_OF_RANGE，不修改日参数或截断到近邻值。日C ABI及头文件保持原样；Windows尚未验证。
