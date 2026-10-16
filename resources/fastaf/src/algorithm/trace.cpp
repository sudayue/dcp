#include "trace.h"
#include "FastAcoustic.h"

// 线程池变量锁
thread_local std::complex<double> tem_top_cp;
thread_local std::complex<double> tem_top_cs;
thread_local double tem_top_rho;
thread_local std::complex<double> tem_bot_cp;
thread_local std::complex<double> tem_bot_cs;
thread_local double tem_bot_rho;
// 单次海面反射最大相干损失是内部模型保护值，不暴露给业务 JSON。
constexpr double kMaxRoughSurfaceLossPerBounceDb = 3.0;

// 根据频率、声速、掠射角和 RMS 浪高计算粗糙真空海面的相干振幅因子。
double RoughSurfaceCoherentFactorLimited(double freq, double soundSpeed,
                                         double grazingAngle,
                                         double rmsSurfaceHeight)
{
    if (freq <= 0.0 || soundSpeed <= 0.0 || rmsSurfaceHeight <= 0.0)
    {
        return 1.0;
    }
    const double k = 2.0 * pi * freq / soundSpeed;
    const double x = k * rmsSurfaceHeight * std::sin(std::abs(grazingAngle));
    double lossDb = 17.37 * x * x;
    lossDb = std::min(lossDb, kMaxRoughSurfaceLossPerBounceDb);
    return std::pow(10.0, -lossDb / 20.0);
}
// 反射计算
void Reflect2D(const parameters &params, Ray2DPoint &oldPoint, Ray2DPoint &newPoint, bool isTop, Vector2d tBdry, Vector2d nBdry,
               double kappa, int &iSegz, int &iSegr, const std::complex<double> tem_cP, const std::complex<double> tem_cS, const double tem_rho)
{
    double freq = params.freqinfo->freq;
    double omega = 2.0 * pi * freq;
    SSPOutput SSPOut; // SSP插值输出
    // double c, cimag, crr, crz, czz, rho;
    // Vector2d gradc;
    double RM, RN, Tg, Th, cnjump, csjump;
    Vector2d rayt, rayn, rayt_tilde, rayn_tilde;
    std::complex<double> kx, kz, kzP, kzS, kzP2, kzS2, mu, f, g, y2, y4, Refl;
    std::complex<double> ch, a, b, d, sb, delta, ddelta;
    // ReflectionCoef RInt; // 初始反射系数，选F的时候才有用
    HSInfo HS;                               // 边界信息
    Matrix<ReflectionCoef, 1, Dynamic> RefC; // 反射系数表
    // int Npts = 0;

    Tg = oldPoint.t.dot(tBdry); // component of ray tangent, along boundary
    Th = oldPoint.t.dot(nBdry); // component of ray tangent, normal to boundary

    // newPoint.NumTopBnc = oldPoint.NumTopBnc + (int)isTop;       // copy number of bottom boundary crossings
    // newPoint.NumBotBnc = oldPoint.NumBotBnc + (1 - (int)isTop); // copy number of top boundary crossings
    newPoint.NumBotBnc = oldPoint.NumBotBnc;    // copy number of bottom boundary crossings 小田改了这里
    newPoint.NumTopBnc = oldPoint.NumTopBnc;    // copy number of top boundary crossings
    newPoint.x = oldPoint.x;                    // copy starting point
    newPoint.t = oldPoint.t - 2.0 * Th * nBdry; // copy starting direction

    // incident unit ray tangent and normal
    EvaluateSSP(oldPoint.x, freq, iSegz, iSegr, *params.SSP, SSPOut);

    rayt = SSPOut.c.real() * oldPoint.t;  // 切向量
    rayn = Vector2d(-rayt.y(), rayt.x()); // 法向量

    rayt_tilde = SSPOut.c.real() * newPoint.t;
    rayn_tilde = Vector2d(rayt_tilde.y(), -rayt_tilde.x());

    RN = 2 * kappa / pow(SSPOut.c.real(), 2) / Th; // boundary curvature correction

    Vector2d rn(rayn_tilde.x() - rayn.x(), rayn_tilde.y() - rayn.y());
    Vector2d rt(rayt_tilde.x() - rayt.x(), rayt_tilde.y() - rayt.y());

    cnjump = -SSPOut.gradc.dot(rn);
    csjump = -SSPOut.gradc.dot(rt);

    if (isTop)
    {
        cnjump = -cnjump;
        RN = -RN;
        HS = params.Bdry->Top.HS;
        RefC = params.ReflectionCoef.RTop;
        // Npts = RefC.size();
    }
    else
    {
        HS = params.Bdry->Bot.HS;
        RefC = params.ReflectionCoef.RBot;
        // Npts = RefC.size();
    }

    RM = Tg / Th;
    RN = RN + RM * (2 * cnjump - RM * csjump) / pow(SSPOut.c.real(), 2);

    switch (params.Beam->BeamType.getBeamCurvatureType())
    {
    case Beam_Mode::Beam_Curvature_Type::MODE_D_Double:
        RN = 2.0 * RN;
        break;
    case Beam_Mode::Beam_Curvature_Type::MODE_Z_Zero:
        RN = 0.0;
        break;
    }

    newPoint.c = SSPOut.c.real();
    newPoint.tau = oldPoint.tau;
    newPoint.p = oldPoint.p + oldPoint.q * RN;
    newPoint.q = oldPoint.q;

    if (HS.BC == BC_Mode::MODE_R_Rigid)
    {
        newPoint.Amp = oldPoint.Amp;
        newPoint.Phase = oldPoint.Phase;
    }
    else if (HS.BC == BC_Mode::MODE_V_Vacuum)
    {
        double coherentFactor = 1.0;
        // 粗糙海面损失只属于顶部真空边界；海底若配置为 vacuum 不应用浪高。
        if (isTop && params.roughSurfaceLoss.enable)
        {
            const double grazingAngle = std::atan2(std::abs(Th), std::abs(Tg));
            coherentFactor = RoughSurfaceCoherentFactorLimited(
                freq, SSPOut.c.real(), grazingAngle,
                params.roughSurfaceLoss.rmsSurfaceHeight);
        }
        newPoint.Amp = oldPoint.Amp * coherentFactor;
        newPoint.Phase = oldPoint.Phase + pi;
    }
    else if (HS.BC == BC_Mode::MODE_F_File)
    {
        ReflectionCoef RInt;
        RInt.theta = RadDeg * abs(atan2(Th, Tg));
        if (RInt.theta > 90)
            RInt.theta = 180.0 - RInt.theta;
        InterpolateReflectionCoefficient(RInt, RefC);
        newPoint.Amp = oldPoint.Amp * RInt.R;
        newPoint.Phase = oldPoint.Phase + RInt.phi;
    }
    else if (HS.BC == BC_Mode::MODE_A_Half_space || HS.BC == BC_Mode::MODE_G_Grain)
    {
        kx = omega * Tg;
        kz = omega * Th;
        if (std::real(tem_cS) > 0.0)
        {
            kzS2 = pow(kx, 2) - pow(omega / tem_cS, 2);
            kzP2 = pow(kx, 2) - pow(omega / tem_cP, 2);
            kzS = sqrt(kzS2);
            kzP = sqrt(kzP2);
            mu = tem_rho * pow(tem_cS, 2);

            y2 = ((kzS2 + pow(kx, 2)) * (kzS2 + pow(kx, 2)) - 4.0 * kzS * kzP * pow(kx, 2)) * mu;
            y4 = kzP * (pow(kx, 2) - kzS2);

            f = pow(omega, 2) * y4;
            g = y2;
        }
        else
        {
            kzP = sqrt(pow(kx, 2) - pow(omega / tem_cP, 2));
            if (real(kzP) == 0.0 && imag(kzP) < 0.0)
                kzP = -kzP;
            f = kzP;
            g = tem_rho;
        }
        Refl = -(SSPOut.rho * f - complex<double>(I1) * kz * g) / (SSPOut.rho * f + complex<double>(I1) * kz * g);
        if (std::abs(Refl) < 1.0e-5) // kill a ray that has lost its energy in reflection
        {
            newPoint.Amp = 0.0;
            newPoint.Phase = oldPoint.Phase;
        }
        else
        {
            newPoint.Amp = std::abs(Refl) * oldPoint.Amp;
            double theta = atan2(Refl.imag(), Refl.real());
            if (theta < 0.0)
            {
                theta = theta + 2 * pi;
            }
            newPoint.Phase = oldPoint.Phase + theta;
            // compute beam-displacement Tindle, Eq. (14)
            if (params.Beam->BeamType.getBeamShiftType() == Beam_Mode::Beam_Shift_Type::MODE_S_Shift) // 波束移动
            {
                ch = oldPoint.c / std::conj(tem_cP);
                double co = oldPoint.t(0) * oldPoint.c;
                double si = oldPoint.t(1) * oldPoint.c;
                double ck = omega / oldPoint.c;

                a = 2 * tem_rho * (1 - pow(abs(ch), 2));
                b = pow(co, 2) - pow(abs(ch), 2);
                d = pow(tem_rho, 2) * pow(si, 2) + b;
                sb = sqrt(b);
                double cco = pow(co, 2);
                double ssi = pow(si, 2);

                std::complex<double> delta;
                if (si != 0.0)
                {
                    delta = a * co / si / (ck * sb * d); // Do we need an abs() on this???
                }
                else
                {
                    delta = 0.0;
                }

                double pdelta = real(delta) / (oldPoint.c / co);
                std::complex<double> ddelta = -a / (ck * sb * d) - a * cco / ssi / (ck * sb * d) + a * cco / (ck * b * sb * d) -
                                              a * co / si / (ck * sb * d * d) * (2 * tem_rho * tem_rho * si * co - 2 * co * si);

                double rddelta = -real(ddelta);
                double sddelta = rddelta / abs(rddelta);
                double theta_bot = atan(tBdry(1) / tBdry(0)); // bottom angle

                newPoint.x.x() = newPoint.x(0) + real(delta) * cos(theta_bot); // range displacement

                newPoint.x.y() = newPoint.x(1) + real(delta) * sin(theta_bot);              // depth displacement
                newPoint.tau = newPoint.tau + pdelta;                                       // phase change
                newPoint.q = newPoint.q + sddelta * rddelta * si * oldPoint.c * oldPoint.p; // beam-width change
            }
        }
    }
}

void InterpolateReflectionCoefficient(ReflectionCoef &RInt, Matrix<ReflectionCoef, 1, Dynamic> &R)
{

    int iLeft = 1;
    int iRight = R.size();
    double thetaIntr = RInt.theta;

    if (thetaIntr < R(iLeft - 1).theta)
    {
        RInt.R = 0.0;
        RInt.phi = 0.0;
    }
    else if (thetaIntr > R(iRight - 1).theta)
    {
        RInt.R = 0.0;
        RInt.phi = 0.0;
    }
    else
    {
        while (iLeft != iRight - 1)
        {
            int iMid = (iLeft + iRight) / 2;
            if (R(iMid - 1).theta > thetaIntr)
            {
                iRight = iMid;
            }
            else
            {
                iLeft = iMid;
            }
        }

        double alpha = (RInt.theta - R(iLeft - 1).theta) / (R(iRight - 1).theta - R(iLeft - 1).theta);
        RInt.R = (1 - alpha) * R(iLeft - 1).R + alpha * R(iRight - 1).R;
        RInt.phi = (1 - alpha) * R(iLeft - 1).phi + alpha * R(iRight - 1).phi;
    }
}

void Distances2D(Vector2d rayx, Vector2d Topx, Vector2d Botx, Vector2d Topn, Vector2d Botn, Vector2d &dTop, Vector2d &dBot, double &DistTop, double &DistBot)
{
    dTop = rayx - Topx;
    dBot = rayx - Botx;

    // Distance (normal to boundary) from the ray to top boundary
    DistTop = -(Topn.x() * dTop.x() + Topn.y() * dTop.y());

    // Distance (normal to boundary) from the ray to bottom boundary
    DistBot = -(Botn.x() * dBot.x() + Botn.y() * dBot.y());

    // std::cout<<"rayx="<<rayx.transpose()<<"Topx="<<Topx.transpose()<<"Botx="<<Botx.transpose()<<"Topn="<<Topn.transpose()<<"Botn="<<Botn.transpose()<<std::endl;
}

ReverbRayEvent BuildReverbEvent(const RayID &rinit, int rayId, int eventIndex,
    bool isTopRefl, const Ray2DPoint &beforePoint, const Ray2DPoint &eventPoint,
    const Ray2DPoint &afterPoint, const BdryPt &boundary, const parameters &params,
    ReverbEventSource source)
{
    (void)beforePoint;
    ReverbRayEvent event;
    event.rayId = rayId;
    event.eventIndex = eventIndex;
    event.sourceIndex = rinit.iSz;
    event.frequencyIndex = rinit.iFreq;
    event.frequencyHz = params.freqinfo ? params.freqinfo->freq : 0.0;
    event.launchAngleDeg = rinit.SrcDeclAngle;
    event.boundaryType = isTopRefl ? 'S' : 'B';
    event.rangeM = eventPoint.x(0);
    event.depthM = eventPoint.x(1);
    event.travelTimeS = eventPoint.tau.real();
    event.pathLengthM = event.travelTimeS * std::max(eventPoint.c, 0.0);
    event.ampBefore = eventPoint.Amp;
    event.ampAfter = afterPoint.Amp;
    event.phaseBeforeRad = eventPoint.Phase;
    event.phaseAfterRad = afterPoint.Phase;
    event.numTopBncBefore = eventPoint.NumTopBnc;
    event.numBotBncBefore = eventPoint.NumBotBnc;
    event.numTopBncAfter = afterPoint.NumTopBnc;
    event.numBotBncAfter = afterPoint.NumBotBnc;
    event.cLocalMps = eventPoint.c;
    if (params.hfmReverbOutput) {
        // 短格式地形只有几何信息，不能从其分段 HS 读取未初始化的地声属性。
        const auto &hs = isTopRefl ? params.Bdry->Top.HS : params.Bdry->Bot.HS;
        if (hs.BC == BC_Mode::MODE_A_Half_space || hs.BC == BC_Mode::MODE_G_Grain) {
            const bool local = is_Long(isTopRefl ? params.atiType : params.btyType);
            event.boundaryCpMps = std::real(local ? boundary.HS.cP : hs.cP);
            event.boundaryCsMps = std::real(local ? boundary.HS.cS : hs.cS);
            event.boundaryRho = local ? boundary.HS.rho : hs.rho;
        }
    } else {
        // 旧事件路径保持原样；其短格式 HS 元数据问题单独记录，不扩展本轮范围。
        event.boundaryCpMps = std::real(boundary.HS.cP);
        event.boundaryCsMps = std::real(boundary.HS.cS);
        event.boundaryRho = boundary.HS.rho;
    }
    event.rayPNorm = eventPoint.p.norm();
    event.rayQNorm = eventPoint.q.norm();
    event.rayP1 = eventPoint.p.x(); event.rayP2 = eventPoint.p.y();
    event.rayQ1 = eventPoint.q.x(); event.rayQ2 = eventPoint.q.y();
    event.source = source;

    // 将入射方向、边界法向和切向统一归一化。掠射角使用入射方向在法向上的
    // 投影计算，因此水平或倾斜边界均可使用同一公式。
    Vector2d incidentDir = eventPoint.c * eventPoint.t;
    const double incidentNorm = incidentDir.norm();
    if (incidentNorm > 0.0) incidentDir /= incidentNorm;
    Vector2d normal = boundary.n;
    const double normalNorm = normal.norm();
    if (normalNorm > 0.0) normal /= normalNorm;
    Vector2d tangent = boundary.t;
    const double tangentNorm = tangent.norm();
    if (tangentNorm > 0.0) tangent /= tangentNorm;

    const double sinGrazing = std::min(
        1.0, std::max(0.0, std::abs(incidentDir.dot(normal))));
    event.grazingAngleDeg = RadDeg * std::asin(sinGrazing);
    event.incidentDirR = incidentDir(0);
    event.incidentDirZ = incidentDir(1);
    event.normalR = normal(0);
    event.normalZ = normal(1);
    event.tangentR = tangent(0);
    event.tangentZ = tangent(1);

    // 这里只记录由 Bellhop 幅度推导的候选 TL/反射损失，不代表已经完成绝对
    // 声压标定。最终是否使用 oneWayTLDb 由下游 RNReverbConfigV2 决定。
    if (event.ampBefore > 0.0)
    {
        event.oneWayTLDb = -20.0 * std::log10(std::max(event.ampBefore, 1.0e-30));
        event.reflectionLossDb = 20.0 * std::log10(
            std::max(event.ampAfter, 1.0e-30) / event.ampBefore);
    }
    return event;
}

void ExtractReverbEventsFromRayPath(const RayID &rinit, int rayId,
    const Ray2DPoint *rayMem, int nSteps, const parameters &params,
    std::vector<ReverbRayEvent> &events, ReverbEventSource source)
{
    if (!rayMem || nSteps <= 0) return;

    // 反射次数在碰撞后的轨迹点发生递增，因此用相邻点计数差识别事件，并取
    // j-1 为碰撞状态、j 为反射后状态、j-2 为碰撞前邻点。
    int eventIndex = static_cast<int>(events.size());
    for (int j = 2; j < nSteps; ++j)
    {
        const int topDelta = rayMem[j].NumTopBnc - rayMem[j - 1].NumTopBnc;
        const int botDelta = rayMem[j].NumBotBnc - rayMem[j - 1].NumBotBnc;
        if (topDelta == 0 && botDelta == 0) continue;

        const bool isTopRefl = topDelta > 0 && botDelta <= 0;
        BdryPt boundary;
        if (isTopRefl)
        {
            int iSegTop = 0;
            Vector2d rTopSeg;
            GetTopSeg(params, rayMem[j - 1].x(0), iSegTop, rTopSeg);
            boundary = params.Top(iSegTop);
        }
        else
        {
            int iSegBot = 0;
            Vector2d rBotSeg;
            GetBotSeg(params, rayMem[j - 1].x(0), iSegBot, rBotSeg);
            boundary = params.Bot(iSegBot);
        }
        events.push_back(BuildReverbEvent(
            rinit, rayId, eventIndex++, isTopRefl,
            rayMem[j - 2], rayMem[j - 1], rayMem[j], boundary, params, source));
    }
    // [相对10.06] V事件为水平距离步长采样，并额外保留反射后点与末点；不要求写CSV再读取。
    // 仅 HfmReverb 收集水体采样；使用压缩前完整轨迹，与 HFM V2 的采样规则一致。
    if (!params.hfmReverbOutput || !params.hfmEvents.includeVolume) return;
    const double stepM = params.hfmEvents.volumeSampleStepM;
    double lastRangeM = -stepM;
    for (int j = 0; j < nSteps; ++j) {
        const auto &point = rayMem[j];
        const bool bounce = j > 0 && (point.NumTopBnc != rayMem[j - 1].NumTopBnc || point.NumBotBnc != rayMem[j - 1].NumBotBnc);
        if (j != nSteps - 1 && !bounce && std::abs(point.x(0) - lastRangeM) < stepM) continue;
        ReverbRayEvent sample;
        sample.rayId = rayId; sample.eventIndex = eventIndex++;
        sample.sourceIndex = rinit.iSz; sample.frequencyIndex = rinit.iFreq;
        sample.frequencyHz = params.freqinfo ? params.freqinfo->freq : 0.0;
        sample.launchAngleDeg = rinit.SrcDeclAngle; sample.boundaryType = 'V';
        sample.rangeM = point.x(0); sample.depthM = point.x(1);
        sample.travelTimeS = point.tau.real(); sample.pathLengthM = sample.travelTimeS * std::max(point.c, 0.0);
        sample.ampBefore = sample.ampAfter = point.Amp;
        sample.phaseBeforeRad = sample.phaseAfterRad = point.Phase;
        sample.cLocalMps = point.c;
        sample.numTopBncBefore = sample.numTopBncAfter = point.NumTopBnc;
        sample.numBotBncBefore = sample.numBotBncAfter = point.NumBotBnc;
        sample.rayP1 = point.p.x(); sample.rayP2 = point.p.y();
        sample.rayQ1 = point.q.x(); sample.rayQ2 = point.q.y();
        sample.rayPNorm = point.p.norm(); sample.rayQNorm = point.q.norm();
        Vector2d direction = point.c * point.t;
        if (direction.norm() > 0.0) direction.normalize();
        sample.incidentDirR = direction.x(); sample.incidentDirZ = direction.y();
        sample.source = source;
        events.push_back(sample);
        lastRangeM = point.x(0);
    }
}

// 射线分配
bool RayInit(RayID &rInit, Vector2d &xs, Ray2DPoint &point0, Vector2d &gradc, double &rho,
             int &IsegTop, int &IsegBot,
             Vector2d &rTopSeg, Vector2d &rBotSeg,
             Vector2d &dEndTop, Vector2d &dEndBot,
             double &DistBegTop, double &DistBegBot,
             const parameters &params)
{
    xs = Vector2d(float(0.0), params.Pos->Sz((rInit.iSz))); // 声源位置向量
    SSPOutput sspOut;
    int iSegz = 0, iSegR = 0;                   // 初始化位置为0
    const double &freq = params.freqinfo->freq; // 获取频率

    if (rInit.iSz < 0 || (rInit.iAlpha >= params.Angles->Nalpha) ||
         (rInit.iAlpha < 0 && !std::isfinite(rInit.alpha)))         // 增加声线负数引入的判断、二分法使用
    {
        // 报错
        return false;
    }

    if (rInit.iAlpha >= 0) 
    {
        rInit.alpha = params.Angles->alpha(rInit.iAlpha); // 二分法引入不存在声线索引，为保证原算法可正常使用
    }
    rInit.SrcDeclAngle = RadDeg * rInit.alpha;        // 获取声源方位角
    rInit.SrcAzimAngle = NAN;                         // 2维没有这个角
    EvaluateSSP(xs, params.freqinfo->freq, iSegz, iSegR, *params.SSP, sspOut);

    gradc = sspOut.gradc; // 获取速度梯度
    rho = sspOut.rho;     // 获取密度

    int IBP = findroot(params.SBP->theta, rInit.SrcDeclAngle);
    double s = (rInit.SrcDeclAngle - params.SBP->theta(IBP)) / (params.SBP->theta(IBP + 1) - params.SBP->theta(IBP));
    double Amp0 = (1 - s) * params.SBP->pat(IBP) + s * params.SBP->pat(IBP + 1); // 获取初始幅度

    if (params.Beam->RunType == Run_Mode::MODE_S_SemiCoherent_TL)
    {
        Amp0 *= sqrt(2.0) * std::abs(std::sin(2 * pi * freq / sspOut.c.real() * xs.y() * std::sin(rInit.alpha)));
    }

    point0.c = sspOut.c.real();
    point0.x = xs;
    point0.t.x() = std::cos(rInit.alpha) / sspOut.c.real();
    point0.t.y() = std::sin(rInit.alpha) / sspOut.c.real();
    point0.p = Vector2d(1.0, 0.0);
    point0.q = Vector2d(0.0, 1.0);
    point0.tau = std::complex<double>(0.0, 0.0);
    point0.Amp = Amp0;
    point0.Phase = 0.0;
    point0.NumTopBnc = 0;
    point0.NumBotBnc = 0;

    if (params.Beam->BeamType.getBeamType() == Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian) // 笛卡尔坐标系下
    {
        point0.q.x() = 0.0;
        point0.q.y() = 0.0;
    }

    GetTopSeg(params, point0.x.x(), IsegTop, rTopSeg);
    GetBotSeg(params, point0.x.x(), IsegBot, rBotSeg);
    Distances2D(point0.x, params.Top(IsegTop).x, params.Bot(IsegBot).x, params.Top(IsegTop).n, params.Bot(IsegBot).n, dEndTop, dEndBot, DistBegTop, DistBegBot);

    if (is_Long(params.atiType))
    {
        tem_top_cp = params.Top(IsegTop).HS.cP; // grab the geoacoustic info for the first segment 获取第一个分段的地声信息
        tem_top_cs = params.Top(IsegTop).HS.cS;
        tem_top_rho = params.Top(IsegTop).HS.rho;
    }
    else
    {
        tem_top_cp = params.Bdry->Top.HS.cP;
        tem_top_cs = params.Bdry->Top.HS.cS;
        tem_top_rho = params.Bdry->Top.HS.rho;
    }
    // 海底判断
    if (is_Long(params.btyType))
    {
        tem_bot_cp = params.Bot(IsegBot).HS.cP; // grab the geoacoustic info for the first segment 获取第一个分段的地声信息
        tem_bot_cs = params.Bot(IsegBot).HS.cS;
        tem_bot_rho = params.Bot(IsegBot).HS.rho;
    }
    else
    {
        tem_bot_cp = params.Bdry->Bot.HS.cP;
        tem_bot_cs = params.Bdry->Bot.HS.cS;
        tem_bot_rho = params.Bdry->Bot.HS.rho;
    }

    if (DistBegTop <= 0.0 || DistBegBot <= 0.0)
    {
        // params.Beam->Nsteps = 1;
        std::cout << "Terminating the ray trace because the source is on or outside the boundaries" << std::endl;
        // 报错
        //  PRTFile << "Terminating the ray trace because the source is on or outside the boundaries" << std::endl;
        return false; // source must be within the medium
    }

    return true;
}

// 第一个point是旧点，第二个point是step的新点，第三个point是如果反射的点
bool RayUpdate(Ray2DPoint &oldPoint, Ray2DPoint &newPoint, Ray2DPoint &new_newPoint, Vector2d &gradc,
               int &IsegTop, int &IsegBot,
               Vector2d &rTopSeg, Vector2d &rBotSeg,
               Vector2d &dEndTop, Vector2d &dEndBot,
               double &DistBegTop, double &DistBegBot,
               double &DistEndTop, double &DistEndBot,
               int &iSegz, int &iSegr,
               bool &isTopRefl, bool &isBotRefl,
               const parameters &params)
{

    SSPOutput SSPOut;
    Vector2d TopnInt, BotnInt, ToptInt, BottInt;

    double sss;

    int iSmallStepCtr = 0;

    isTopRefl = isBotRefl = false; // 初始化反射标志位

    // 计算一步
    Step2D(oldPoint,
           newPoint,
           params.Top(IsegTop).x,
           params.Top(IsegTop).n,
           params.Bot(IsegBot).x,
           params.Bot(IsegBot).n,
           params,
           rTopSeg,
           rBotSeg,
           iSegz,
           iSegr);
    std::complex<double> tem_cP_Top = params.Bdry->Top.HS.cP;
    std::complex<double> tem_cS_Top = params.Bdry->Top.HS.cS;
    double tem_rho_Top = params.Bdry->Top.HS.rho;
    if ((newPoint.x.x() < rTopSeg.x()) || (newPoint.x.x() > rTopSeg.y()))
    {
        // std::cout<< "rTopSeg"<<std::endl;
        GetTopSeg(params, newPoint.x.x(), IsegTop, rTopSeg);

        if (is_Long(params.atiType))
        {
            tem_top_cp = params.Top(IsegTop).HS.cP; // grab the geoacoustic info for the new segment 获取新分段的地声信息
            tem_top_cs = params.Top(IsegTop).HS.cS;
            tem_top_rho = params.Top(IsegTop).HS.rho;
        }
        else
        {
            tem_top_cp = params.Bdry->Top.HS.cP;
            tem_top_cs = params.Bdry->Top.HS.cS;
            tem_top_rho = params.Bdry->Top.HS.rho;
        }
    }
    std::complex<double> tem_cP_Bot = params.Bdry->Bot.HS.cP;
    std::complex<double> tem_cS_Bot = params.Bdry->Bot.HS.cS;
    double tem_rho_Bot = params.Bdry->Bot.HS.rho;
    // New bathymetry segment? 新的海底形状？
    if ((newPoint.x.x() < rBotSeg.x()) || (newPoint.x.x() > rBotSeg.y()))
    {
        // std::cout<< "rBotSeg"<<std::endl;
        GetBotSeg(params, newPoint.x.x(), IsegBot, rBotSeg);
        if (is_Long(params.btyType))
        {
            tem_bot_cp = params.Bot(IsegBot).HS.cP; // grab the geoacoustic info for the new segment 获取新分段的地声信息
            tem_bot_cs = params.Bot(IsegBot).HS.cS;
            tem_bot_rho = params.Bot(IsegBot).HS.rho;
        }
        else
        {
            tem_bot_cp = params.Bdry->Bot.HS.cP;
            tem_bot_cs = params.Bdry->Bot.HS.cS;
            tem_bot_rho = params.Bdry->Bot.HS.rho;
        }
    }

    Distances2D(newPoint.x,
                params.Top(IsegTop).x, params.Bot(IsegBot).x,
                params.Top(IsegTop).n, params.Bot(IsegBot).n,
                dEndTop, dEndBot,
                DistEndTop, DistEndBot);

    if (DistBegTop > 0.0 && DistEndTop <= 0.0)
    {                     // test top reflection
        isTopRefl = true; // 顶部反射标志位
        if (is_Curve(params.atiType))
        {
            double sss = dEndTop.dot(params.Top(IsegTop).t) / params.Top(IsegTop).Len;
            TopnInt.x() = (1 - sss) * params.Top(IsegTop).Noden.x() + +sss * params.Top(IsegTop + 1).Noden.x();
            TopnInt.y() = (1 - sss) * params.Top(IsegTop).Noden.y() + sss * params.Top(IsegTop + 1).Noden.y();
            ToptInt.x() = (1 - sss) * params.Top(IsegTop).Nodet.x() + sss * params.Top(IsegTop + 1).Nodet.x();
            ToptInt.y() = (1 - sss) * params.Top(IsegTop).Nodet.y() + sss * params.Top(IsegTop + 1).Nodet.y();
        }
        else
        {
            ToptInt = params.Top(IsegTop).t;
            TopnInt = params.Top(IsegTop).n;
        }
        // 海面反射
        Reflect2D(params, newPoint, new_newPoint, true, ToptInt, TopnInt, params.Top(IsegTop).Kappa, iSegz, iSegr, tem_top_cp, tem_top_cs, tem_top_rho);
        new_newPoint.NumTopBnc = newPoint.NumTopBnc + 1;
        new_newPoint.NumBotBnc = newPoint.NumBotBnc;
        Distances2D(new_newPoint.x,
                    params.Top(IsegTop).x, params.Bot(IsegBot).x,
                    params.Top(IsegTop).n, params.Bot(IsegBot).n,
                    dEndTop, dEndBot,
                    DistEndTop, DistEndBot);
    }
    else if (DistBegBot > 0.0 && DistEndBot <= 0.0)
    {                     // test bottom reflection
        isBotRefl = true; // 底部反射标志位
        if (is_Curve(params.btyType))
        {
            double sss = dEndBot.dot(params.Bot(IsegBot).t) / params.Bot(IsegBot).Len;
            BotnInt.x() = (1 - sss) * params.Bot(IsegBot).Noden.x() + sss * params.Bot(IsegBot + 1).Noden.x();
            BotnInt.y() = (1 - sss) * params.Bot(IsegBot).Noden.y() + sss * params.Bot(IsegBot + 1).Noden.y();
            BottInt.x() = (1 - sss) * params.Bot(IsegBot).Nodet.x() + sss * params.Bot(IsegBot + 1).Nodet.x();
            BottInt.y() = (1 - sss) * params.Bot(IsegBot).Nodet.y() + sss * params.Bot(IsegBot + 1).Nodet.y();
        }
        else
        {
            BotnInt = params.Bot(IsegBot).n;
            BottInt = params.Bot(IsegBot).t;
        }
        //海底反射
        Reflect2D(params, newPoint, new_newPoint, false, BottInt, BotnInt, params.Bot(IsegBot).Kappa, iSegz, iSegr, tem_bot_cp , tem_bot_cs, tem_bot_rho);
        new_newPoint.NumTopBnc = newPoint.NumTopBnc;
        new_newPoint.NumBotBnc = newPoint.NumBotBnc + 1;
        Distances2D(new_newPoint.x,
                    params.Top(IsegTop).x, params.Bot(IsegBot).x,
                    params.Top(IsegTop).n, params.Bot(IsegBot).n,
                    dEndTop, dEndBot,
                    DistEndTop, DistEndBot);
    }

    return (isBotRefl || isTopRefl); // 若反射，返回true，否则返回false
}

bool RayTerminate(Ray2DPoint &Point, int &Nsteps, int is,
                  double &DistBegTop, double &DistEndTop, double &DistBegBot, double &DistEndBot,
                  const parameters &params)
{
    // 检查何时终止声线
    if (std::abs(Point.x.x()) > params.Beam->Box.r || std::abs(Point.x.y()) > params.Beam->Box.z ||
        Point.Amp < 0.005 ||
        (DistBegTop < 0.0 && DistEndTop < 0.0) ||
        (DistBegBot < 0.0 && DistEndBot < 0.0) /*|| (Point.t(0)<0.0)*/)
    { // ray escape condition
        // std::cout << "Ray terminated at step " << is << std::endl;
        Nsteps = is + 1;
        return true;
    }
    else if (is >= MaxN - 3)
    { // storage limit exceeded
        // PRTFile << "Warning in TraceRay2D: Insufficient storage for ray trajectory" << std::endl;
        // 报错
        // std::cout << "Warning in TraceRay2D: Insufficient storage for ray trajectory" << std::endl;
        Nsteps = is;
        return true;
    }

    DistBegTop = DistEndTop;
    DistBegBot = DistEndBot;
    return false; // ray continues
}

// 声线计算的主函数
bool RayMainMode(RayID &rinit, Ray2DPoint *rayMem, int &Nsteps, const parameters &params)
{
    Vector2d gradc, xs;
    double rho;
    double DistBegTop, DistEndTop, DistBegBot, DistEndBot;
    Vector2d dEndTop, dEndBot, TopnInt, BotnInt, ToptInt, BottInt;
    int IsegTop = 0, IsegBot = 0, iSegz = 0, iSegr = 0;
    Vector2d rTopSeg, rBotSeg;

    bool isTopRefl = false, isBotRefl = false; // 初始化反射标志位

    int is = 0;  // iStep
    Nsteps = -1; // 初始化Nsteps为-1，表示还没有计算完成

    bool BounceFlag = false; // 反射标志位，初始化为false
    // 初始化声线
    bool isInit = RayInit(rinit, xs, rayMem[0], gradc, rho,
                          IsegTop, IsegBot,
                          rTopSeg, rBotSeg,
                          dEndTop, dEndBot, DistBegTop, DistBegBot, params);
    if (!isInit)
    {
        Nsteps = 1;
        return false;
    }

    // 声线计算
    while (true)
    {

        bool isRefl = RayUpdate(rayMem[is], rayMem[is + 1], rayMem[is + 2], gradc,
                                IsegTop, IsegBot,
                                rTopSeg, rBotSeg,
                                dEndTop, dEndBot,
                                DistBegTop, DistBegBot, DistEndTop, DistEndBot,
                                iSegz, iSegr,
                                isTopRefl, isBotRefl,
                                params);

        if (Nsteps >= 0 && is >= Nsteps)
        {
            Nsteps = is + 2;
            // std::cout<<"Ray terminated at step "<<is<<std::endl;
            break;
        }
        // 若反射
        is += (isRefl ? 2 : 1); // 若反射，内部计算了两步，所以is+2，否则只计算了一步，所以is+1

        if (RayTerminate(rayMem[is], Nsteps, is,
                         DistBegTop, DistEndTop, DistBegBot, DistEndBot,
                         params))
            break;

        // std::cout<<"is :"<<is<<"  ray.x: "<<rayMem[is].x.transpose()<<"  Amp:"<<rayMem[is].Amp<<std::endl;

        if (isRefl)
            BounceFlag = true;
    }

    return BounceFlag; // 若反射，返回true，否则返回false
}
// 声压计算主程序
bool MainFieldMode(RayID &rinit, std::complex<float> *uAllSource, std::complex<float> *vAllSource, std::complex<float> *hAllSource,
                   EigenInfo *eigen, ArrInfo &arrInfo, const parameters &params,
                   std::vector<RayCollison>* legacyRayCollisions,
                   std::vector<ReverbRayEvent>* reverbEvents, int rayId)
{
    Vector2d gradc, xs;
    double DistBegTop, DistEndTop, DistBegBot, DistEndBot;
    Vector2d dEndTop, dEndBot, TopnInt, BotnInt, ToptInt, BottInt;
    int IsegTop = 0, IsegBot = 0, iSegz = 0, iSegr = 0;
    Vector2d rTopSeg, rBotSeg;

    bool isTopRefl = false, isBotRefl = false; // 初始化反射标志位

    Ray2DPoint point0, point1, point2; // 第一个点的内存
    point2.c = NAN;
    InfluenceRayInfo inflray;
    bool BounceFlag = false; // 反射标志位，初始化为false
    // 初始化声线
    bool isInit = RayInit(rinit, xs, point0, gradc, inflray.rho_0,
                          IsegTop, IsegBot,
                          rTopSeg, rBotSeg,
                          dEndTop, dEndBot, DistBegTop, DistBegBot, params);

    if (!isInit)
        return false;

    Init_Influence(
        inflray, point0, rinit, gradc, *params.Pos, *params.Angles, *params.Beam, *params.SSP,
        params.freqinfo->freq, iSegr, iSegz);

    int32_t iSmallStepCtr = 0;
    int32_t is = 0;     // index for a step along the ray
    int32_t Nsteps = 0; // not actually needed in TL mode, debugging only

    // 声压计算
    std::string controlMessage;
    while (true)
    {
        if (CheckFastAcousticControl(params.executionControl, controlMessage) != FastAcousticStatus::kSucceeded)
        {
            return false;
        }
        bool isRefl = RayUpdate(point0, point1, point2, gradc,
                                IsegTop, IsegBot,
                                rTopSeg, rBotSeg,
                                dEndTop, dEndBot,
                                DistBegTop, DistBegBot, DistEndTop, DistEndBot,
                                iSegz, iSegr,
                                isTopRefl, isBotRefl,
                                params);

        if (!Step_Influence(point0, point1, inflray, is, uAllSource, vAllSource, hAllSource,
                            params.Bdry, params.SSP, params.Pos, params.Beam, iSegr, iSegz, params.freqinfo->freq,
                            eigen, &arrInfo, params.is_Velocity))
        {
            // printf("Step_Influence terminated ray\n");
            break;
        }

        ++is;
        if (isRefl)
        {
            if (legacyRayCollisions != nullptr)
            {
                RayCollison col;
                col.NumBotBnc = point1.NumBotBnc;
                col.x1 = point0.x(0);
                col.z1 = point0.x(1);
                col.x2 = point1.x(0);
                col.z2 = point1.x(1);
                legacyRayCollisions->push_back(col);
            }
            if (reverbEvents != nullptr)
            {
                const BdryPt &boundary =
                    isTopRefl ? params.Top(IsegTop) : params.Bot(IsegBot);
                reverbEvents->push_back(BuildReverbEvent(
                    rinit,
                    rayId,
                    static_cast<int>(reverbEvents->size()),
                    isTopRefl,
                    point0,
                    point1,
                    point2,
                    boundary,
                    params,
                    ReverbEventSource::MODE_TL));
            }
            if (!Step_Influence(point1, point2, inflray, is, uAllSource, vAllSource, hAllSource,
                                params.Bdry, params.SSP, params.Pos, params.Beam, iSegr, iSegz, params.freqinfo->freq,
                                eigen, &arrInfo, params.is_Velocity))
                break;
            point0 = point2;
            ++is;
            BounceFlag = true; // 反射标志位
        }
        else
        {
            point0 = point1;
        }

        bool isTerminate = RayTerminate(point0, Nsteps, is,
                                        DistBegTop, DistEndTop, DistBegBot, DistEndBot,
                                        params);

        if (isTerminate)
            break;
    }

    return BounceFlag; // 若反射，返回true，否则返回false
}

int findroot(VectorXd &SBP_theta, double SrcDeclAngle)
{
    if (SBP_theta.size() < 2)
        throw std::invalid_argument("Bellhop 指向性至少需要两个角度");
    const auto end = SBP_theta.data() + SBP_theta.size();
    const auto upper = std::upper_bound(SBP_theta.data(), end, SrcDeclAngle);
    const auto index = static_cast<int>(upper - SBP_theta.data()) - 1;
    return std::max(0, std::min(index, static_cast<int>(SBP_theta.size()) - 2));
}
