#include "test.h"



// 假设 Gaussian 函数已定义
double gaussian(double x, double mean, double stddev, double max_value) {
    double exponent = -((x - mean) * (x - mean)) / (2 * stddev * stddev);
    return max_value * exp(exponent);
}


std::vector<Eigen::Vector2d> generateGaussianTerrain(double A, double x0, double sigma, double base_depth, int num_points, double x_start, double x_end) {   
    
    std::vector<Eigen::Vector2d> result(num_points);
    for (int i = 0; i < num_points; ++i) {
        double x = x_start + i * ((x_end - x_start) / (num_points - 1)); // 根据给定的x范围计算当前点的x坐标
        // 计算地形高度（相对于基础深度）
        result[i].x() = x;
        result[i].y() = base_depth - A * exp(-pow((x - x0), 2) / (2 * pow(sigma, 2)));
    }

    return result;
}



void Munk() //测试Munk
{
    int Numthreads = 4;
    ThreadPool threadPool(Numthreads); // 4个线程
    bhc_interface interface(threadPool);
    //bhc_interface interface;

   
    interface.setNumThreads(Numthreads);
    interface.set_Freq(50.0);
    interface.set_SSP_mode(SSP_Mode::MODE_S_cCubic);
    interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

    VectorXd z(27);
    VectorXd alphaR(27);
    VectorXd alphaI = VectorXd::Zero(27);
    VectorXd rho = VectorXd::Ones(27);
    VectorXd betaR = VectorXd::Zero(27);
    VectorXd betaI = VectorXd::Zero(27);
    z << 0,200,250,400,600,800,1000,1200,1400,1600,1800,2000,2200,2400,2600,2800,3000,3200,3400,3600,3800,4000,4200,4400,4600,4800,5000;
    alphaR << 1548.52,1530.29,1526.69,1517.78,1509.49,1504.3,1501.38,1500.14,1500.12,1501.02,1502.57,1504.62,1507.02,1509.69,1512.55,1515.56,1518.67,1521.85,1525.1,1528.38,1531.7,1535.04,1538.39,1541.76,1545.14,1548.52,1551.91;
    SSP_1D ssp1d;
    ssp1d.alphaI = alphaI;
    ssp1d.alphaR = alphaR;
    ssp1d.betaI = betaI;
    ssp1d.betaR = betaR;
    ssp1d.rho = rho;
    ssp1d.z = z;
    interface.set_SSP_1D(ssp1d);
    interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
    interface.set_BottomLine(5000.0,1600.0,0.0,0.8,0.0,1.8);


    VectorXd Sz(1);
    Sz << 1000.0;
    interface.set_Sz(Sz);
    interface.set_Rz(0,5000.0,501);
    interface.set_Rr(0.0,100.0,1001,true);
    interface.set_RunMode(Run_Mode::MODE_R_Ray);
    interface.set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);

    interface.set_Angle(-20.3,20.3,50);
    interface.set_Deltas(50.0);
    interface.set_Box(101,5500.0);
    interface.set_Velocity_enable(false); //算振速


    interface.run();
    interface.export_result("test");

    // //测试get
    // interface.get_Angles();
    // interface.get_Sz();
    // interface.get_Rz();
    // interface.get_Rr();
    // interface.get_ATI();
    // interface.get_BTY();
    // interface.get_freq();
    // interface.get_BeamStructure();
    // interface.get_BottomLine();
    // interface.get_SurfaceLine();
    // interface.get_ReflCoef_Bottom();
    // interface.get_ReflCoef_Top();
    // std::cout<<"get OK"<<std::endl;


}

void Munk_Bty() //带高斯海底的Munk
{
    int Numthreads = 20;
    ThreadPool threadPool(Numthreads); // 5个线程
    bhc_interface interface(threadPool);
    //bhc_interface interface;

   
    interface.setNumThreads(Numthreads);
    interface.set_Freq(50.0);
    interface.set_SSP_mode(SSP_Mode::MODE_S_cCubic);
    interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

    VectorXd z(27);
    VectorXd alphaR(27);
    VectorXd alphaI = VectorXd::Zero(27);
    VectorXd rho = VectorXd::Ones(27);
    VectorXd betaR = VectorXd::Zero(27);
    VectorXd betaI = VectorXd::Zero(27);
    z << 0,200,250,400,600,800,1000,1200,1400,1600,1800,2000,2200,2400,2600,2800,3000,3200,3400,3600,3800,4000,4200,4400,4600,4800,5000;
    alphaR << 1548.52,1530.29,1526.69,1517.78,1509.49,1504.3,1501.38,1500.14,1500.12,1501.02,1502.57,1504.62,1507.02,1509.69,1512.55,1515.56,1518.67,1521.85,1525.1,1528.38,1531.7,1535.04,1538.39,1541.76,1545.14,1548.52,1551.91;
    SSP_1D ssp1d;
    ssp1d.alphaI = alphaI;
    ssp1d.alphaR = alphaR;
    ssp1d.betaI = betaI;
    ssp1d.betaR = betaR;
    ssp1d.rho = rho;
    ssp1d.z = z;
    interface.set_SSP_1D(ssp1d);
    interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
    interface.set_BottomLine(5000.0,1600.0,0.0,0.8,0.0,1.8);
    

    //高斯山
    int num_points = 1000;
    double A = 4000; // 高度差, 从最大深度到最小深度的差值
    double x0 = 50000; // 中心位置
    double sigma = 10000; // 宽度参数
    double base_depth = 5000; // 基础深度
    double x_start_meters = 0; // x轴起始值（0米）
    double x_end_meters = 100000; // x轴结束值（从100公里变为100000米）
    std::vector<Vector2d> bty = generateGaussianTerrain(A, x0, sigma, base_depth,num_points, x_start_meters, x_end_meters);
    interface.set_BTY(bty,bdryType_Mode::MODE_NONE);

    VectorXd Sz(1);
    Sz << 1000.0;
    interface.set_Sz(Sz);
    interface.set_Rz(0,5000.0,501);
    interface.set_Rr(0.0,100.0,1001,true);
    interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    interface.set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);

    interface.set_Angle(-20.3,20.3,3000);
    interface.set_Deltas(50.0);
    interface.set_Box(101,5500.0);
    interface.set_Velocity_enable(false); //算振速

    interface.run();

    interface.export_Pressure("MunkB_Coh_bty_c.bin");
    interface.export_Vertical_Velocity("MunkB_Coh_bty_c_V.bin");
    interface.export_Horizontal_Velocity("MunkB_Coh_bty_c_H.bin");






}















void DickinsB()
{
    int Numthreads = 20;
    ThreadPool threadPool(Numthreads); // 5个线程
    bhc_interface interface(threadPool);
    //bhc_interface interface;

   
    interface.setNumThreads(Numthreads);


    interface.set_Freq(230);
    interface.set_SSP_mode(SSP_Mode::MODE_C_cLinear);
    interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

    VectorXd z(23);
    VectorXd alphaR(23);
    VectorXd alphaI = VectorXd::Zero(23);
    VectorXd rho = VectorXd::Ones(23);
    VectorXd betaR = VectorXd::Zero(23);
    VectorXd betaI = VectorXd::Zero(23);
    z << 0,38,50,70,100,140,160,170,200,215,250,300,370,450,500,700,900,1000,1250,1500,2000,2500,3000;
    alphaR << 1476.7,1476.7,1472.6,1468.8,1467.2,1471.6,1473.6,1473.6,1472.7,1472.2,1471.6,1471.6,1472,1472.7,1473.1,1474.9,1477,1478.1,1480.7,1483.8,1490.5,1498.3,1506.5;

    SSP_1D ssp1d;
    ssp1d.alphaI = alphaI;
    ssp1d.alphaR = alphaR;
    ssp1d.betaI = betaI;
    ssp1d.betaR = betaR;
    ssp1d.rho = rho;
    ssp1d.z = z;
    interface.set_SSP_1D(ssp1d);
    interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
    interface.set_BottomLine(3000.0,1550.0,0.0,0.5,0.0,1.5);

    std::vector<Vector2d> btyPts(5);
    btyPts[0] <<0.0,3000;
    btyPts[1] <<10000.0,3000;
    //btyPts[2] <<20000.0,3000;
    btyPts[2] <<20000.0,500;
    btyPts[3] <<30000.0,3000;
    btyPts[4] <<100000.0,3000;

    interface.set_BTY(btyPts,bdryType_Mode::MODE_NONE);

    VectorXd Sz(1);
    Sz << 18.0;
    interface.set_Sz(Sz);
    interface.set_Rz(0,3000.0,601);
    interface.set_Rr(0.0,100.0,1001,true);
    interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    interface.set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);

    interface.set_Angle(-89.0,89,100000);
    interface.set_Deltas(0.0);
    interface.set_Box(101,3100.0);
    interface.set_Velocity_enable(false); //算振速


    interface.run();

    interface.export_Pressure("DickinsB.bin");
    interface.export_Vertical_Velocity("DickinsB_V.bin");
    interface.export_Horizontal_Velocity("DickinsB_H.bin");

}


// void DickinsBray()
// {
//     int Numthreads = 5;
//     ThreadPool  threadPool(Numthreads);
//     bhc_interface interface;
//     std::string filename = "test3.ray";

//       
//     interface.setNumThreads(Numthreads);

//     interface.set_Freq(230);
//     interface.set_SSP_mode(SSP_Mode::MODE_C_cLinear);
//     interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
//     interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

//     VectorXd z(23);
//     VectorXd alphaR(23);
//     VectorXd alphaI = VectorXd::Zero(23);
//     VectorXd rho = VectorXd::Ones(23);
//     VectorXd betaR = VectorXd::Zero(23);
//     VectorXd betaI = VectorXd::Zero(23);
//     z << 0,38,50,70,100,140,160,170,200,215,250,300,370,450,500,700,900,1000,1250,1500,2000,2500,3000;
//     alphaR << 1476.7,1476.7,1472.6,1468.8,1467.2,1471.6,1473.6,1473.6,1472.7,1472.2,1471.6,1471.6,1472,1472.7,1473.1,1474.9,1477,1478.1,1480.7,1483.8,1490.5,1498.3,1506.5;

//     interface.set_SSP_1D(alphaR, alphaI, rho, betaR, betaI, z);
//     interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
//     interface.set_BottomLine(3000.0,1550.0,0.0,0.5,0.0,1.5);    

    
//     std::vector<Vector2d> btyPts(5);
//     btyPts[0] <<0.0,3000;
//     btyPts[1] <<10000.0,3000;
//     btyPts[2] <<20000.0,500;
//     btyPts[3] <<30000.0,3000;       
//     btyPts[4] <<100000.0,3000;
//     interface.set_BTY(btyPts,bdryType_Mode::MODE_NONE);

//     VectorXd Sz(1);
//     Sz << 18.0;
//     interface.set_Sz(Sz);
//     interface.set_Rz(0,3000.0,201);
//     interface.set_Rr(0.0,100.0,1001,true);
//     interface.set_RunMode(Run_Mode::MODE_R_Ray);

//     interface.set_Angle(-18.9,18.9,501);
//     interface.set_Deltas(0.0);
//     interface.set_Box(51,3100.0);

//     interface.setup();
//     interface.runRay();

//     interface.export_ray(filename);


// }

// void Gulf_ray_rd(){
//     int Numthreads = 5;
//     ThreadPool  threadPool(Numthreads);
//     bhc_interface interface;
//     std::string filename = "test4.ray";

//    
//     interface.setNumThreads(Numthreads);

//     interface.set_Freq(50);
//     interface.set_SSP_mode(SSP_Mode::MODE_Q_Quad);
//     interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
//     interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

//     VectorXd z(10);
//     VectorXd alphaR(10);
//     VectorXd alphaI = VectorXd::Zero(10);
//     VectorXd rho = VectorXd::Ones(10);
//     VectorXd betaR = VectorXd::Zero(10);
//     VectorXd betaI = VectorXd::Zero(10);
//     z << 0,200,700,800,1200,1500,2000,3000,4000,5000;
//     alphaR << 1536,1506,1503,1508,1508,1497,1500,1512,1528,1545;
//     interface.set_SSP_1D(alphaR, alphaI, rho, betaR, betaI, z);

//     MatrixXd cMat(10,9);
//     VectorXd zList(10);
//     VectorXd rList(10);
//     zList << 0,200,700,800,1200,1500,2000,3000,4000,5000;
//     rList << 0,12.5,25.0,37.5,50.0,75.0,100.0,125.0,201.0;
//     cMat << 1536,1506,1503,1508,1508,1497,1500,1512,1528,1545,
//             1536,1508.75,1503,1507,1506.6,1497,1500,1512,1528,1545,
//             1536,1511.5,1503,1506,1505,1497,1500,1512,1528,1545,
//             1536,1514.25,1502.75,1505,1503.75,1497,1500,1512,1528,1545,
//             1536,1517,1502.5,1504,1502.5,1497,1500,1512,1528,1545,
//             1536,1520,1502,1503,1500.5,1497,1500,1512,1528,1545,
//             1536,1524,1502,1501.5,1499,1497,1500,1512,1528,1545,
//             1536,1528,1502,1500,1497,1497,1500,1512,1528,1545,
//             1536,1528,1502,1500,1497,1497,1500,1512,1528,1545;
//     // std::cout << "cMat:\n" << cMat << std::endl;

//     interface.set_SSP_2D(cMat, zList, rList);
//     interface.set_SSP_mode(SSP_Mode::MODE_Q_Quad);

//     interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
//     interface.set_BottomLine(5000.0,1800.0,0.0,0.1,0.0,2.0);

//     std::vector<Vector2d> btyPts(8);
//     btyPts[0] <<0.0,5000;
//     btyPts[1] <<12.5,5000;
//     btyPts[2] <<25.0,5000;
//     btyPts[3] <<37.5,5000;
//     btyPts[4] <<50.0,5000;
//     btyPts[5] <<75.0,5000;
//     btyPts[6] <<100.0,5000;
//     btyPts[7] <<125.0,5000;

//     interface.set_BTY(btyPts,bdryType_Mode::MODE_NONE);

//     VectorXd Sz(1);
//     Sz << 300.0;
//     interface.set_Sz(Sz);
//     interface.set_Rz(0,5000.0,101);
//     interface.set_Rr(0.0,125.0,1001,true);
//     interface.set_RunMode(Run_Mode::MODE_R_Ray);

//     interface.set_Angle(-14.0,14.0,29);
//     interface.set_Deltas(1000.0);
//     interface.set_Box(124.9,5500.0);

//     interface.setup();
//     interface.runRay();

//     interface.export_ray(filename);

// }

// void GulfB_rd_geo(){
//     int Numthreads = 5;
//     ThreadPool threadPool(Numthreads);
//     bhc_interface interface;
//     std::string filename = "test5.ray";

//    
//     interface.setNumThreads(Numthreads);

//     interface.set_Freq(50);
//     interface.set_SSP_mode(SSP_Mode::MODE_Q_Quad);
//     interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
//     interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

//     VectorXd z(10);                                     //深度
//     VectorXd alphaR(10);                                //纵波速度
//     VectorXd alphaI = VectorXd::Zero(10);               //横波速度
//     VectorXd rho = VectorXd::Ones(10);                  //表面密度
//     VectorXd betaR = VectorXd::Zero(10);                //纵波衰减
//     VectorXd betaI = VectorXd::Zero(10);                //横波衰减
//     z << 0,200,700,800,1200,1500,2000,3000,4000,5000;   
//     alphaR << 1536,1506,1503,1508,1508,1497,1500,1512,1528,1545;

//     interface.set_SSP_1D(alphaR, alphaI, rho, betaR, betaI, z);

//     MatrixXd cMat(10,9);
//     VectorXd zList(10);
//     VectorXd rList(9);
//     zList << 0,200,700,800,1200,1500,2000,3000,4000,5000;
//     rList << 0,12.5,25.0,37.5,50.0,75.0,100.0,125.0,201.0;   
//     cMat << 1536,1506,1503,1508,1508,1497,1500,1512,1528,1545,
//             1536,1508.75,1503,1507,1506.6,1497,1500,1512,1528,1545,
//             1536,1511.5,1503,1506,1505,1497,1500,1512,1528,1545,
//             1536,1514.25,1502.75,1505,1503.75,1497,1500,1512,1528,1545,
//             1536,1517,1502.5,1504,1502.5,1497,1500,1512,1528,1545,
//             1536,1520,1502,1503,1500.5,1497,1500,1512,1528,1545,
//             1536,1524,1502,1501.5,1499,1497,1500,1512,1528,1545,
//             1536,1528,1502,1500,1497,1497,1500,1512,1528,1545,
//             1536,1528,1502,1500,1497,1497,1500,1512,1528,1545;

//     interface.set_SSP_2D(cMat, zList, rList);
//     interface.set_SSP_mode(SSP_Mode::MODE_Q_Quad);

//     interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
//     interface.set_BottomLine(5000.0,1545.0,0.0,0.5,0.0,1.0);//海深 纵波声速 横波声速 纵波衰减 横波衰减 表面密度

//     std::vector<Vector2d> btyPts(8);
//     btyPts[0] <<0.0,5000;
//     btyPts[1] <<12.5,5000;
//     btyPts[2] <<25.0,5000;
//     btyPts[3] <<37.5,5000;
//     btyPts[4] <<50.0,5000;
//     btyPts[5] <<75.0,5000;
//     btyPts[6] <<100.0,5000;
//     btyPts[7] <<125.0,5000; 

//     interface.set_BTY(btyPts,bdryType_Mode::MODE_NONE);

//     VectorXd Sz(1);
//     Sz << 300.0;
//     interface.set_Sz(Sz);
//     interface.set_Rz(0,5000.0,251);
//     interface.set_Rr(0.0,200.0,1001,true);
//     interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);

//     interface.set_Angle(-14.0,14.0,0);
//     interface.set_Deltas(0.0);
//     interface.set_Box(199.9,5500.0);

//     interface.setup();
//     interface.runRay();

//     interface.export_ray(filename);


// }   




// void Seamount_R(){
//     int Numthreads = 5;
//     ThreadPool threadPool(Numthreads);
//     bhc_interface interface;
//     std::string filename = "test6.ray";

//    
//     interface.setNumThreads(Numthreads);

//     interface.set_Freq(50);
//     interface.set_SSP_mode(SSP_Mode::MODE_S_cCubic);
//     interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
//     interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

//     VectorXd z(27);
//     VectorXd alphaR(27);
//     VectorXd alphaI = VectorXd::Zero(27);
//     VectorXd rho = VectorXd::Ones(27);
//     VectorXd betaR = VectorXd::Zero(27);
//     VectorXd betaI = VectorXd::Zero(27);
//     z << 0,200,250,400,600,800,1000,1200,1400,1600,1800,2000,2200,2400,2600,2800,3000,3200,3400,3600,3800,4000,4200,4400,4600,4800,5000;
//     alphaR <<1548.52,1530.29,1526.69,1517.78,1509.49,1504.3,1501.38,1500.14,1500.12,1501.02,1502.57,1504.62,1507.02,1509.69,1512.55,1515.56,1518.67,1521.85,1525.1,1528.38,1531.7,1535.04,1538.39,1541.76,1545.14,1548.52,1551.91;
//     interface.set_SSP_1D(alphaR, alphaI, rho, betaR, betaI, z);
//     interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
//     interface.set_BottomLine(5000.0,1600,0.0,0.0,0.0,1.8);


//     // 设置均值和标准差
//   double mean = 50.5;    // 均值为50.5，最大值处
//   double stddev = 20.0;  // 标准差，控制分布的宽度
//   double max_value = 1500; // 50.5处的最大值为1500

//   // 创建从0到102.01的x序列，步长为1.01
//   std::vector<double> x;
//   for (double i = 0; i <= 102.01; i += 1.01) {
//       x.push_back(i);
//   }

//   // 生成对应的高斯分布值，并计算5000减去该值
//   std::vector<double> y;
//   for (double xi : x) {
//       double value = gaussian(xi, mean, stddev, max_value);
//       y.push_back(5000 - value);  // 从5000减去高斯值
//   }

//   // 创建一个存储 BTY 坐标的数组
//   std::vector<Eigen::Vector2d> btyPts(101); // 创建一个大小为101的Vector2d数组

//   // 将 x 和 y 的值存入 btyPts 中
//   for (size_t i = 0; i < 101; ++i) {
//       btyPts[i] << x[i], y[i];  // 将每个 x 和 y 的组合存入对应的 btyPts
//   }

// //   // 打印 btyPts 的内容
// //   for (const auto& pt : btyPts) {
// //       std::cout << pt.transpose() << std::endl;
// //   }

//   interface.set_BTY(btyPts, bdryType_Mode::MODE_NONE);

//   VectorXd Sz(1);
//   VectorXd Rz(1);
//   VectorXd Rr(1);
//   Sz << 1000.0;
//   Rz << 1000.0;
//   Rr << 101.0;
//   interface.set_Sz(Rr);
//   interface.set_Rz(Rz);
//   interface.set_Rr(Rr,true);
//   interface.set_RunMode(Run_Mode::MODE_R_Ray);

//   interface.set_Angle(-14.0,14.0,71);
//   interface.set_Deltas(100.0);
//   interface.set_Box(102.0,5500.0);
//   interface.setup();
//   interface.runRay();

//   interface.export_ray(filename);

// }


// void Varbounds_C(){
//     int Numthreads = 5;
//     ThreadPool threadPool(Numthreads);
//     bhc_interface interface;
//     std::string filename = "test7.ray";
//    
//     interface.setNumThreads(Numthreads);

//     interface.set_Freq(50);
//     interface.set_SSP_mode(SSP_Mode::MODE_S_cCubic);
//     interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
//     interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

// //生成ati文件
//       // 定义常数
//       double A = 90.451;  // 正弦波的振幅
//       double B = 2 * M_PI /101*5;  // 正弦波的频率，周期为505
//       double C = 0.0;  // 相位偏移，假设为0
//       double D = 90.451;  // 偏移量
  
//       // 创建从0到101的r序列，步长为1.01
//       std::vector<double> x;
//       for (double i = 0.0; i <= 102.01; i += 1.01) {
//           x.push_back(i);
//       }
  
//       // 计算对应的z值
//       std::vector<double> y;
//       for (double xi : x) {
//           double yi = A * sin(B * xi + C) + D;  // 使用正弦函数生成z值
//           y.push_back(yi);
//       }
  
//     //   // 输出r和z值
//     //   for (size_t i = 0; i < x.size(); ++i) {
//     //       std::cout << x[i] << " " << y[i] << std::endl;
//     //   }
//       // 创建一个存储 ATI 坐标的数组
//   std::vector<Eigen::Vector2d> atiPts(101); // 创建一个大小为101的Vector2d数组
//   // 将 x 和 y 的值存入 atiPts 中
//   for (size_t i = 0; i < 101; ++i) {
//     atiPts[i] << x[i], y[i];  // 将每个 x 和 y 的组合存入对应的 btyPts
//   }
// //   // 打印 atiPts 的内容
// //   for (const auto& pt : atiPts) {
// //       std::cout << pt.transpose() << std::endl;
// //   }

//   interface.set_ATI(atiPts, bdryType_Mode::MODE_NONE);
      
//     VectorXd z(27);
//     VectorXd alphaR(27);
//     VectorXd alphaI = VectorXd::Zero(27);
//     VectorXd rho = VectorXd::Ones(27);
//     VectorXd betaR = VectorXd::Zero(27);
//     VectorXd betaI = VectorXd::Zero(27);
//     z << 0,200,250,400,600,800,1000,1200,1400,1600,1800,2000,2200,2400,2600,2800,3000,3200,3400,3600,3800,4000,4200,4400,4600,4800,5000;
//     alphaR << 1548.52,1530.29,1526.69,1517.78,1509.49,1504.3,1501.38,1500.14,1500.12,1501.02,1502.57,1504.62,1507.02,1509.69,1512.55,1515.56,1518.67,1521.85,1525.1,1528.38,1531.7,1535.04,1538.39,1541.76,1545.14,1548.52,1551.91;
//     interface.set_SSP_1D(alphaR, alphaI, rho, betaR, betaI, z);

//     interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
//     interface.set_BottomLine(5000.0,1600,0.0,0.0,0.0,1.8);


// //生成bty文件
//     // 设置均值和标准差
//   double mean = 50.5;    // 均值为50.5，最大值处
//   double stddev = 20.0;  // 标准差，控制分布的宽度
//   double max_value = 1500; // 50.5处的最大值为1500
//   // 创建从0到102.01的m序列，步长为1.01
//   std::vector<double> m;
//   for (double i = 0; i <= 102.01; i += 1.01) {
//       m.push_back(i);
//   }
//   // 生成对应的高斯分布值，并计算5000减去该值
//   std::vector<double> n;
//   for (double mi : m) {
//       double value = gaussian(mi, mean, stddev, max_value);
//       n.push_back(5000 - value);  // 从5000减去高斯值
//   }
//   // 创建一个存储 BTY 坐标的数组
//   std::vector<Eigen::Vector2d> btyPts(101); // 创建一个大小为101的Vector2d数组
//   // 将 m 和 y 的值存入 btyPts 中
//   for (size_t i = 0; i < 101; ++i) {
//       btyPts[i] << m[i], n[i];  // 将每个 m 和 y 的组合存入对应的 btyPts
//   }
// //   // 打印 btyPts 的内容
// //   for (const auto& pt : btyPts) {
// //       std::cout << pt.transpose() << std::endl;
// //   }

//   interface.set_BTY(btyPts, bdryType_Mode::MODE_NONE);

//   VectorXd Sz(1);
//   Sz << 1000.0;
//   interface.set_Sz(Sz);

//   interface.set_Rz(0,5000.0,501);
//   interface.set_Rr(0,101.0,501,true);
//   interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);

//   interface.set_Angle(-14.0,14.0,0);
//   interface.set_Deltas(100.0);
//   interface.set_Box(102.0,5500.0);
//   interface.setup();
//   interface.runRay();

//   interface.export_ray(filename);
// }


// void gulf_Raytrace(){
//     int Numthreads = 5;
//     ThreadPool threadPool(Numthreads);
//     bhc_interface interface;
//     std::string filename = "test8.ray";

//    
//     interface.setNumThreads(Numthreads);
//     interface.set_Freq(50);
//     interface.set_SSP_mode(SSP_Mode::MODE_Q_Quad);
//     interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
//     interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

//     VectorXd z(10);
//     VectorXd alphaR(10);
//     VectorXd alphaI = VectorXd::Zero(10);   
//     VectorXd rho = VectorXd::Ones(10);
//     VectorXd betaR = VectorXd::Zero(10);
//     VectorXd betaI = VectorXd::Zero(10);
//     z << 0,200,700,800,1200,1500,2000,3000,4000,5000;
//     alphaR << 1536,1506,1503,1508,1508,1497,1500,1512,1528,1545;
//     interface.set_SSP_1D(alphaR, alphaI, rho, betaR, betaI, z);
//     interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
//     interface.set_BottomLine(5000.0,1800,0.1,0.0,0.0,2.0);
   
//     VectorXd Sz(1);
//     Sz << 300.0;
//     interface.set_Sz(Sz);

//     interface.set_Rz(0,5000.0,101);
//     interface.set_Rr(0,200.0,1001,true);
//     interface.set_RunMode(Run_Mode::MODE_R_Ray);

//     interface.set_Angle(-10.0,10.0,51);
//     interface.set_Deltas(0.0);
//     interface.set_Box(201.0,5500.0);
//     interface.setup();
//     interface.runRay();

//     interface.export_ray(filename);



// }


void test_Arr() //测试到达结构
{
    int Numthreads = 20;
    ThreadPool threadPool(Numthreads); // 5个线程
    bhc_interface interface(threadPool);
    //bhc_interface interface;

   
    interface.setNumThreads(Numthreads);
    interface.set_Freq(50.0);
    interface.set_SSP_mode(SSP_Mode::MODE_S_cCubic);
    interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

    VectorXd z(27);
    VectorXd alphaR(27);
    VectorXd alphaI = VectorXd::Zero(27);
    VectorXd rho = VectorXd::Ones(27);
    VectorXd betaR = VectorXd::Zero(27);
    VectorXd betaI = VectorXd::Zero(27);
    z << 0,200,250,400,600,800,1000,1200,1400,1600,1800,2000,2200,2400,2600,2800,3000,3200,3400,3600,3800,4000,4200,4400,4600,4800,5000;
    alphaR << 1548.52,1530.29,1526.69,1517.78,1509.49,1504.3,1501.38,1500.14,1500.12,1501.02,1502.57,1504.62,1507.02,1509.69,1512.55,1515.56,1518.67,1521.85,1525.1,1528.38,1531.7,1535.04,1538.39,1541.76,1545.14,1548.52,1551.91;
    SSP_1D ssp1d;
    ssp1d.alphaI = alphaI;
    ssp1d.alphaR = alphaR;
    ssp1d.betaI = betaI;
    ssp1d.betaR = betaR;
    ssp1d.rho = rho;
    ssp1d.z = z;
    interface.set_SSP_1D(ssp1d);
    interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
    interface.set_BottomLine(5000.0,1600.0,0.0,0.8,0.0,1.8);


    VectorXd Sz(1),Rz(1);
    Sz << 1000.0;
    interface.set_Sz(Sz);
    Rz << 5000.0;
    interface.set_Rz(Rz);
    interface.set_Rr(0.0,100.0,101,true);
    interface.set_RunMode(Run_Mode::MODE_A_Arrivals);
    interface.set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);

    interface.set_Angle(-20.3,20.3,1000);
    interface.set_Deltas(50.0);
    interface.set_Box(101,5500.0);
    interface.set_Velocity_enable(false); //算振速


    interface.run();
    interface.export_result("test_Arr");
    std::cout << "Run Finished" << std::endl;
}









RayInfo memory_Copy_Ray() //测试内存拷贝
{
    int Numthreads = 20;
    ThreadPool threadPool(Numthreads); // 5个线程
    bhc_interface interface(threadPool);
    //bhc_interface interface;

   
    interface.setNumThreads(Numthreads);
    interface.set_Freq(50.0);
    interface.set_SSP_mode(SSP_Mode::MODE_S_cCubic);
    interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

    VectorXd z(27);
    VectorXd alphaR(27);
    VectorXd alphaI = VectorXd::Zero(27);
    VectorXd rho = VectorXd::Ones(27);
    VectorXd betaR = VectorXd::Zero(27);
    VectorXd betaI = VectorXd::Zero(27);
    z << 0,200,250,400,600,800,1000,1200,1400,1600,1800,2000,2200,2400,2600,2800,3000,3200,3400,3600,3800,4000,4200,4400,4600,4800,5000;
    alphaR << 1548.52,1530.29,1526.69,1517.78,1509.49,1504.3,1501.38,1500.14,1500.12,1501.02,1502.57,1504.62,1507.02,1509.69,1512.55,1515.56,1518.67,1521.85,1525.1,1528.38,1531.7,1535.04,1538.39,1541.76,1545.14,1548.52,1551.91;
    SSP_1D ssp1d;
    ssp1d.alphaI = alphaI;
    ssp1d.alphaR = alphaR;
    ssp1d.betaI = betaI;
    ssp1d.betaR = betaR;
    ssp1d.rho = rho;
    ssp1d.z = z;
    interface.set_SSP_1D(ssp1d);
    interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
    interface.set_BottomLine(5000.0,1600.0,0.0,0.8,0.0,1.8);


    VectorXd Sz(2); //2个声源
    Sz << 1000.0,1100.0;
    interface.set_Sz(Sz);
    interface.set_Rz(0,5000.0,501);
    interface.set_Rr(0.0,100.0,1001,true);
    interface.set_RunMode(Run_Mode::MODE_R_Ray);
    interface.set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);

    interface.set_Angle(-20.3,20.3,50);
    interface.set_Deltas(50.0);
    interface.set_Box(101,5500.0);
    interface.set_Velocity_enable(false); //算振速


    interface.run();

    //声线拷贝测试
    RayInfo copy_ray = interface.get_RayInfo();
    // int len_ray = copy_ray.NRays;
    // for(int i = 0; i < len_ray; i++)
    // {
    //   std::cout << "NStep" << copy_ray.rayResult[i].Nsteps << std::endl;
    // }

    return copy_ray;
}



Field_output memory_Copy_Field(bool is_deep_copy) //测试 field 内存拷贝
{
    int Numthreads = 20;
    ThreadPool threadPool(Numthreads); // 5个线程
    bhc_interface interface(threadPool);
    //bhc_interface interface;

   
    interface.setNumThreads(Numthreads);
    interface.set_Freq(50.0);
    interface.set_SSP_mode(SSP_Mode::MODE_S_cCubic);
    interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

    VectorXd z(27);
    VectorXd alphaR(27);
    VectorXd alphaI = VectorXd::Zero(27);
    VectorXd rho = VectorXd::Ones(27);
    VectorXd betaR = VectorXd::Zero(27);
    VectorXd betaI = VectorXd::Zero(27);
    z << 0,200,250,400,600,800,1000,1200,1400,1600,1800,2000,2200,2400,2600,2800,3000,3200,3400,3600,3800,4000,4200,4400,4600,4800,5000;
    alphaR << 1548.52,1530.29,1526.69,1517.78,1509.49,1504.3,1501.38,1500.14,1500.12,1501.02,1502.57,1504.62,1507.02,1509.69,1512.55,1515.56,1518.67,1521.85,1525.1,1528.38,1531.7,1535.04,1538.39,1541.76,1545.14,1548.52,1551.91;
    SSP_1D ssp1d;
    ssp1d.alphaI = alphaI;
    ssp1d.alphaR = alphaR;
    ssp1d.betaI = betaI;
    ssp1d.betaR = betaR;
    ssp1d.rho = rho;
    ssp1d.z = z;
    interface.set_SSP_1D(ssp1d);
    interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
    interface.set_BottomLine(5000.0,1600.0,0.0,0.8,0.0,1.8);


    VectorXd Sz(2); //2个声源
    Sz << 1000.0,1100.0;
    interface.set_Sz(Sz);
    interface.set_Rz(0,5000.0,501);
    interface.set_Rr(0.0,100.0,1001,true);
    interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    interface.set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);

    interface.set_Angle(-20.3,20.3,50);
    interface.set_Deltas(50.0);
    interface.set_Box(101,5500.0);
    interface.set_Velocity_enable(false); //算振速


    interface.run();

    //某个声源的声压拷贝测试
    Field_output U = interface.get_U(0,is_deep_copy);
    // for(int i = 0; i < U.range_num; i++)
    // {
    //   for(int j = 0; j < U.depth_num; j++)
    //   {
    //     std::cout << "U(" << i << "," << j << ")=" << U.Data[i*U.depth_num+j] << std::endl;
    //   }
    // }

    return U;
}


void test_write_json(std::string filename)
{
    int Numthreads = 20;
    ThreadPool threadPool(Numthreads); // 5个线程
    bhc_interface interface(threadPool);
    //bhc_interface interface;
    interface.setNumThreads(Numthreads);
    
    interface.set_SSP_mode(SSP_Mode::MODE_S_cCubic);
    interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface.set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda);

    VectorXd z(27);
    VectorXd alphaR(27);
    VectorXd alphaI = VectorXd::Zero(27);
    VectorXd rho = VectorXd::Ones(27);
    VectorXd betaR = VectorXd::Zero(27);
    VectorXd betaI = VectorXd::Zero(27);
    z << 0,200,250,400,600,800,1000,1200,1400,1600,1800,2000,2200,2400,2600,2800,3000,3200,3400,3600,3800,4000,4200,4400,4600,4800,5000;
    alphaR << 1548.52,1530.29,1526.69,1517.78,1509.49,1504.3,1501.38,1500.14,1500.12,1501.02,1502.57,1504.62,1507.02,1509.69,1512.55,1515.56,1518.67,1521.85,1525.1,1528.38,1531.7,1535.04,1538.39,1541.76,1545.14,1548.52,1551.91;
    SSP_1D ssp1d;
    ssp1d.alphaI = alphaI;
    ssp1d.alphaR = alphaR;
    ssp1d.betaI = betaI;
    ssp1d.betaR = betaR;
    ssp1d.rho = rho;
    ssp1d.z = z;

    interface.set_SSP_1D(ssp1d);
    interface.set_bottom_Type(BC_Mode::MODE_A_Half_space);
    interface.set_BottomLine(5000.0,1600.0,0.0,0.8,0.0,1.8);


    VectorXd Sz(1);
    Sz << 1000.0;
    interface.set_Sz(Sz);
    interface.set_Rz(0,5000.0,501);
    interface.set_Rr(0.0,100.0,1001,true);
    interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    interface.set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);

    interface.set_Angle(-89,89,1000);
    interface.set_Deltas(0);
    interface.set_Box(101,5500.0);
    interface.set_Velocity_enable(true); //算振速

    interface.run();
    interface.to_json(filename);
}
void test_read_json(std::string filename)
{
    bhc_interface interface;
    interface.from_json(filename); //读取json文件
    int numThreads = interface.getNumThreads(); //获取线程数
    ThreadPool threadPool(numThreads); //实例化线程池
    interface.setThreadPool(threadPool); //设置线程池
    interface.run(); //运行

    //去掉文件名的后缀
    size_t lastDotPos = filename.find_last_of('.');
    std::string filenameWithoutLastExt = (lastDotPos == std::string::npos) 
        ? filename 
        : filename.substr(0, lastDotPos);
    
    interface.export_result(filenameWithoutLastExt);

}