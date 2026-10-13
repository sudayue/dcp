#include "util.h"

//线性插值
void linspace(double a, double b, int n, Eigen::VectorXd &x)
{
    if (n < 1) {
        std::cout<<"linspace: Number of elements must be at least 1"<<std::endl;
        return;
    }

    x.resize(n);
    if (n == 1) {
        x[0] = a;
        return;
    }

    double h = (b - a) / (n - 1);
    for (int i = 0; i < n - 1; ++i)
    {
        x[i] = a + i * h;
    }
    x[n - 1] = b; // 手动设置最后一个元素为 b
}


//插值(废弃)
void SubTab(VectorXd &x, int Nx)
{
    double deltax;

    if (Nx >= 3)
    {
        if (x[2] == -999.9)
        {
            if (x[1] == -999.9)
            {
                x[1] = x[0];
            }
            deltax = (x[1] - x[0]) / (Nx - 1);
            for (int i = 0; i < Nx; ++i)
            {
                x[i] = x[0] + i * deltax;
            }
        }
    }
}


//某种排序
void Sort(VectorXd &x, int N)
{
    if (N == 1)
        return;

    double xTemp;
    int IRight, ILeft, IMiddle;

    for (int I = 1; I < N; ++I)
    {
        xTemp = x[I];

        if (xTemp < x[0])
        {
            for (int j = I; j > 0; --j)
            {
                x[j] = x[j - 1];
            }
            x[0] = xTemp;
        }
        else if (xTemp < x[I - 1])
        {
            IRight = I - 1;
            ILeft = 0;

            while (IRight > ILeft + 1)
            {
                IMiddle = (ILeft + IRight) / 2;
                if (xTemp < x[IMiddle])
                {
                    IRight = IMiddle;
                }
                else
                {
                    ILeft = IMiddle;
                }
            }

            for (int j = I; j > IRight + 1; --j)
            {
                x[j] = x[j - 1];
            }
            x[IRight] = xTemp;
        }
    }
}




int GetNumJobs(const Position *Pos, const AnglesStructure *Angles)//获取任务量
{   
    //任务量 = 角度数 * 声源数
    int ret = 1;
    ret *= Angles->Nalpha;
    ret *= Pos->NSz;
    return ret;
}


bool GetJobIndex(RayID &rinit,int Job,const Position *Pos, const AnglesStructure *Angles)//计算任务索引
{
    rinit.iAlpha = Job % Angles->Nalpha; //计算出第某个声源的第几个声线
    Job /= Angles->Nalpha; //计算出第几个声源
    rinit.iSz = Job; // 计算出第几个声源

    return (rinit.iSz<Pos->NSz); //判断是否超出声源数

}

size_t GetFieldAddr(int32_t isz, int32_t id, int32_t ir,const Position *Pos)
{
    return ((size_t)isz
    * (size_t)Pos->NRz_per_range + (size_t)id)
    * (size_t)Pos->NRr + (size_t)ir;
}




double spacing(double const& x)
{
    return std::abs(std::nextafter(x,0.0)-x);
}




bool isSmallValue(double delta, double ref,bool const_thresh)
{
    const double threadshold = const_thresh? float(1.0e-4) : double(1.0e3) * spacing(ref);
    return delta < threadshold;
}

int32_t BinarySearchGT(const Eigen::VectorXd& vec, double target) {
    int32_t low = -1;  // Low is excluded
    int32_t hi = vec.size() - 1;  // Hi is included
    
    while (low < hi) {
        int32_t t = (low + hi + 1) / 2; // Round up
        
        if (vec(t) <= target) {
            low = t;
        } else if (t <= 0) {
            return 0;
        } else if (vec(t - 1) <= target) {
            return t;
        } else {
            hi = t - 1;
        }
    }
    
    return hi;
}






//检查
bool is_MODE_Ray(const BeamStructure &beam)
{
    return (beam.RunType == Run_Mode::MODE_R_Ray);
}
bool is_MODE_EigenRay(const BeamStructure &beam)
{
    return (beam.RunType == Run_Mode::MODE_E_EigenRay ||
           beam.RunType == Run_Mode::MODE_EA_EigenRay_Arrivals);
}
bool is_MODE_Arrivals(const BeamStructure &beam)
{
    return (beam.RunType == Run_Mode::MODE_A_Arrivals ||
           beam.RunType == Run_Mode::MODE_EA_EigenRay_Arrivals);
}
bool is_MODE_Incoherent(const BeamStructure &beam)
{
    return (beam.RunType == Run_Mode::MODE_I_Incoherent_TL);
}
bool is_MODE_Coherent(const BeamStructure &beam)
{
    return (beam.RunType == Run_Mode::MODE_C_Coherent_TL);
}
bool is_MODE_SemiCoherent(const BeamStructure &beam)
{
    return (beam.RunType == Run_Mode::MODE_S_SemiCoherent_TL);
}





bool is_CervenyInfl(const BeamStructure &beam)
{   
    auto beamType = beam.BeamType.getBeamType();
    return ((beamType== Beam_Mode::Beam_Type::MODE_R_Cerveny_rayCentered)||
            (beamType == Beam_Mode::Beam_Type::MODE_C_Cerveny_Cartesian));
}
bool is_GeometricInfl(const BeamStructure &beam)
{   
    auto beamType = beam.BeamType.getBeamType();

    return ((beamType == Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian) ||
            (beamType == Beam_Mode::Beam_Type::MODE_g_Geometric_rayCentered)||
            (beamType == Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian) ||
            (beamType == Beam_Mode::Beam_Type::MODE_b_Gaussian_rayCentered));
}

bool is_SGBInfl(const BeamStructure &beam)
{
    return ((beam.BeamType.getBeamType() == Beam_Mode::Beam_Type::MODE_S_Gaussian_Simple));
}
bool is_CartesianInfl(const BeamStructure &beam)
{   
    auto beamType = beam.BeamType.getBeamType();
    return ((beamType == Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian) ||
            (beamType == Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian) ||
            (beamType == Beam_Mode::Beam_Type::MODE_C_Cerveny_Cartesian));

}

bool is_RayCenInfl(const BeamStructure &beam)
{   
    auto beamType = beam.BeamType.getBeamType();
    return ((beamType == Beam_Mode::Beam_Type::MODE_g_Geometric_rayCentered) ||
            (beamType == Beam_Mode::Beam_Type::MODE_b_Gaussian_rayCentered) ||
            (beamType == Beam_Mode::Beam_Type::MODE_R_Cerveny_rayCentered));

}
bool is_HatGeomInfl(const BeamStructure &beam)
{
    auto beamType = beam.BeamType.getBeamType();
    return ((beamType == Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian) ||
            (beamType == Beam_Mode::Beam_Type::MODE_g_Geometric_rayCentered));
}

bool is_GaussianGeomInfl(const BeamStructure &beam)
{
    auto beamType = beam.BeamType.getBeamType();
    return ((beamType == Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian) ||
            (beamType == Beam_Mode::Beam_Type::MODE_b_Gaussian_rayCentered));
}

std::complex<float> cpxd2cpxf(const std::complex<double>&a)
{
    return std::complex<float>(float(a.real()),float(a.imag()));
}


std::complex<double> cpxf2cpxd(const std::complex<float>&a)
{
    return std::complex<double>(double(a.real()),double(a.imag()));
}