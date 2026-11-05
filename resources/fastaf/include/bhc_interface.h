#ifndef BELLHOPIFACE_H
#define BELLHOPIFACE_H

#include "bhc_params.h"
#include "fast_ray_preview.h"
#include "ray_region_analyzer.h"
#include <memory>
#include "ThreadPool.h"



class bhc_interface_PIMPL;


//只作为一个参数表，不涉及具体的计算过程
class bhc_interface {
    public:
        bhc_interface(); //构造函数
        bhc_interface(ThreadPool& pool); //计算前需要传入一个线程池
        ~bhc_interface();
        parameters &getParams() const; //获取参数
        parameters getParams_Copy() const; //获取参数的副本
        const parameters& getParams_const() const ; //获取参数
        bhc_output &getOutput() const; //获取输出
        bhc_output getOutput_Copy() const; //获取输出的副本
        const bhc_output& getOutput_const() const ; //获取输出

        //json相关
        void from_json(const std::string& jsonPath); //从json读取参数
        // [相对10.06] 内存JSON入口复用文件解析逻辑；当前HFM业务仍调用from_json读取生成的配置文件。
        void from_json_value(const bhc_json& input); // 内存环境输入，复用同一解析流程
        void from_env(const std::string& envPath); //从env读取参数
        void to_json(const std::string& jsonPath) const; //将参数写入json

        //一些config
        void setNumThreads(int numThreads); //设置线程数
        void setThreadPool(ThreadPool& pool); //设置线程池
        int getNumThreads() const;            // 获取调用者设置的线程配额
        /** @brief 已准备求解的本机分工数；每项至少32条声线，不足32条仍由一项完成。
         * 无池或串行模式返回1；不改变线程配额，不拆分到其他节点，也不表示瞬时CPU并发数。
         */
        size_t GetWorkerCount() const;

        void run(); //运行
        void clearResults(); //清空结果
        //运行的函数，整合进run了
        void runRay(); //计算声线
        void runArrivals(); //计算到达点
        void runField(); //计算不相干
        void runEigenRay(); //计算特征声线

        FastRayPreviewResult calculateFastRayPreview(
            FastRayPreviewOptions options) const;
        void exportFastRayPreview(
            const std::string& filename,
            const std::string& cntStr,
            FastRayPreviewOptions options) const;

        // void reduceField(); //合并声场
        /*参数设置类*/
        //频率
        void set_Freq(double freq); //设置频率
        void set_freqvec(VectorXd freqvec); //设置频率向量

        //角度
        void set_Angle(const VectorXd &angles_in);
        void set_Angle(const double &start, const double &end, const int &Nalpha); //设置角度范围（插值）
        //SSP
        void set_SSP_1D(SSP_1D &ssp); //设置SSP
        void set_SSP_2D(SSP_2D &ssp); //设置SSP（2D）
        void set_SSP_mode(SSP_Mode mode); //设置SSP模式
        void set_AttenUnit(Atten_Mode mode); //设置衰减单位

        //接收与发射
        void set_Sz(const VectorXd &Sz); //设置声源深度
        void set_Sz(const double &start, const double &end, const int &NSz);//设置声源深度（插值）
        void set_Rr(const VectorXd &Rr,bool is_km);//设置水平接收
        void set_Rr(const double &start, const double &end, const int &NRr,bool is_km); //设置水平接收（插值）
        void set_Rz(const VectorXd &Rz);//设置垂直接收
        void set_Rz(const double &start, const double &end, const int &NRz); //设置垂直接收（插值）

        // 边界条件设置类
        void set_surface_Type(BC_Mode bc); //设置边界条件类型
        void set_bottom_Type(BC_Mode bc); //设置底部边界条件类型
        void set_ATI(const std::vector<Vector2d> &atiPts, const bdryType_Mode &atiType); //设置ATI
        void set_ATI(const std::vector<Vector2d> &atiPts, const std::vector<HSInfo2> &atiHS,const bdryType_Mode &atiType);
        void set_BTY(const std::vector<Vector2d> &btyPts, const bdryType_Mode &btyType); //设置BTY
        void set_BTY(const std::vector<Vector2d> &btyPts, const std::vector<HSInfo2> &btyHS, const bdryType_Mode &btyType);
        void set_BottomLine(double zTemp,double alphaR,double alphaI,double betaR,double betaI,double rho); //设置底部半空间
        void set_SurfaceLine(double zTemp,double alphaR,double alphaI,double betaR,double betaI,double rho); //设置表面半空间
        void set_Surface_Grain(double zTemp,double Mz); //设置表面粒子
        void set_Bottom_Grain(double zTemp,double Mz); //设置底部粒子

        //波束选项
        void set_BeamType(Beam_Mode::Beam_Type type); //射线类型
        void set_BeamShiftType(Beam_Mode::Beam_Shift_Type type);//设置位移类型
        void set_BeamCurvatureType(Beam_Mode::Beam_Curvature_Type type); //设置曲率类型
        void set_BeamWidthType(Beam_Mode::Beam_Width_Type type); //设置波束宽度类型
        void set_GridType(Grid_Mode type); //设置网格类型
        void set_Box(float r, float z); //设置传播范围
        void set_Deltas(float deltas); //设置网格步长
        void set_SourceType(Source_Mode type); //设置源类型
        void set_RunMode(Run_Mode mode);//运行模式
        void set_Velocity_enable(bool is_Velocity); //设置是否计算振速
        //void setNimage_iBeamWindow_Component(int Nimage, int iBeamWindow, char Component);//设置图像数目和窗口大小
        //void setEpsMultiplier_rLoop(float epsMultiplier, float rLoop);

        //反射系数
        void set_ReflCoef_Top(std::vector<ReflectionCoef> ReflCoef); //设置顶部反射系数
        void set_ReflCoef_Bottom(std::vector<ReflectionCoef> ReflCoef); //设置底部反射系数

        //指向性
        void set_SBP(const VectorXd &pat,const VectorXd &theta);//设置指向性

        //get
        VectorXd get_Angles();
        BeamStructure get_BeamStructure();
        std::vector<Vector2d> get_ATI();
        std::vector<Vector2d> get_BTY();
        VectorXd get_BottomLine();
        VectorXd get_SurfaceLine();
        double get_freq();
        std::vector<ReflectionCoef> get_ReflCoef_Top();
        std::vector<ReflectionCoef> get_ReflCoef_Bottom();
        std::pair<VectorXd, VectorXd> get_SBP();
        SSP_1D get_SSP_1D();
        SSP_2D get_SSP_2D();
        VectorXd get_Sz();
        VectorXd get_Rr();
        VectorXd get_Rz();

        //输出到某数据结构
        Field_output get_U(int srcIndex,bool is_deep_copy=true) ; //获取某个声源复声压
        Field_output get_V(int srcIndex,bool is_deep_copy=true) ; //获取某个声源复垂直振速
        Field_output get_H(int srcIndex,bool is_deep_copy=true) ; //获取某个声源水平振速
        Field_output get_U_AllSources(bool is_deep_copy=true) ; //获取全部声源的复声压
        Field_output get_V_AllSources(bool is_deep_copy=true) ; //获取全部声源的垂直振速
        Field_output get_H_AllSources(bool is_deep_copy=true) ; //获取全部声源的水平振速
        
        std::complex<float> *get_u(int srcIndex) ; //获取某个声源复声压
        std::complex<float> *get_v(int srcIndex) ; //获取某个声源复垂直振速
        std::complex<float> *get_h(int srcIndex) ; //获取某个声源水平振速
        std::complex<float> *get_u_AllSources() ; //获取全部声源的复声压
        std::complex<float> *get_v_AllSources() ; //获取全部声源的垂直振速
        std::complex<float> *get_h_AllSources() ; //获取全部声源的水平振速
        
        RayInfo get_RayInfo(); //获取射线信息
        ArrInfo get_Arrivals(); //获取某个声源的到达点信息

        std::vector<AcousticFeatureRayPoint> collectAcousticFeatureRayPoints() const;
        FastHighValueRangeReport calculateFastHighValueRangeReport(
            double targetDepthM,
            AnalyzerOptions options = AnalyzerOptions{}) const;
        FastHighValueRangeVectors calculateFastHighValueRanges(
            double targetDepthM,
            double ampThreshold,
            AnalyzerOptions options = AnalyzerOptions{}) const;
        void exportFastHighValueRangeJson(
            const std::string& outputPath,
            double targetDepthM,
            AnalyzerOptions options = AnalyzerOptions{}) const;

        void export_result(std::string filename,std::string cnt_str,int mode); //导出结果到文件
        //打印到文件
        void export_ray(std::string filename,std::string cnt_str); //导出声线数据
        void export_lightweight_ray(std::string filename, std::string cnt_str) const;
        void export_ray_hjq(std::string filename,std::string cnt_str); //导出会聚区声线数据
        void export_ray_RL(std::string filename,std::string cnt_str); // 导出混响模型所需声线数据
        void export_ray_arr(std::string filename,std::string cnt_str,std::vector<double>targets); //导出本征声线数据
        void export_ray_arrout(std::string filename,std::string cnt_str); // 导出到达结构声线
        void export_Pressure(std::string filename); //导出声压场数据
        void export_Pressure2shd(std::string filename); //导出声压场数据到.shd中，符合bellhopftr规范
        void export_tlt(std::string filename, std::string cnt_str);         // 导出传播损失数据 
        void export_Horizontal_Velocity(std::string filename); //水平振速数据
        void export_Vertical_Velocity(std::string filename); //垂直振速数据
        void export_Arrivals(std::string filename); //导出到达点数据
        void export_eigenray(std::string filename); //导出本征声线
        
        // 垂直阵列相关
        void set_TxVerticalArray(const TxVerticalArrayConfig& config);
        void set_TxVerticalArraySteerAngle(double steerAngleDeg);
        void recomputeTxVerticalArrayPressure();
        TxVerticalArrayConfig get_TxVerticalArray() const;
        void runBroadbandField();
        void set_frequency_weights(VectorXd weights);
        Field_output get_U_VerticalArray(bool is_deep_copy = true);
        std::vector<float> get_BroadbandIntensity() const;
        void export_TxArrayWeights(std::string filename) const;
        void export_reverb_events_with_ray(
            std::string filename, std::string cnt_str) const;
        void export_reverb_events_with_tl(
            std::string filename, std::string cnt_str) const;

        bhc_output *output; //输出
        parameters *params; //输入

    private:
        void input_setup(); //设置输入参数
        void output_setup(); //设置输出参数
        
        void init(); //初始化
        void setup(); //设置参数
        //json输出相关
        void angles_to_json(bhc_json& out) const;
        void positions_to_json(bhc_json& out) const;
        void ssp_to_json(bhc_json& out)const;
        void boundary_to_json(bhc_json& out)const;
        void BeamType_to_json(bhc_json& out)const;
        void refl_to_json( bhc_json& out)const;
        void SBP_to_json(bhc_json& out)const;
        void tx_vertical_array_to_json(bhc_json& out) const;
        void rough_surface_loss_to_json(bhc_json& out) const;
        
        //json输入相关
        void json_to_angles(const bhc_json& in);
        void json_to_positions(const bhc_json& in);
        void json_to_ssp(const bhc_json& in);
        void json_to_boundary(const bhc_json& in);
        void json_to_BeamType(const bhc_json& in);
        void json_to_refl(const bhc_json& in);
        void json_to_SBP(const bhc_json& in);
        void json_to_tx_vertical_array(const bhc_json& in);
        void json_to_rough_surface_loss(const bhc_json& in);

        // bhc_output *output; //输出
        // parameters *params; //输入
        // std::atomic<int> sharedJobID;//共享任务ID
        ThreadPool *threadPool; //线程池

        int NumThreads; //线程数
        size_t totalTasks; //任务数
        size_t field_size; //场大小
        Ray2DPoint *workMem_Ray; // 共享内存区域
        
        bool is_setup = false; //是否设置了参数
        std::unique_ptr<bhc_interface_PIMPL> impl;
    };
#endif // BELLHOPIFACE_H
