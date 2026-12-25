/* 该文件作用：根据监控台的状态模型绘制等边三角形拓扑，统一节点和连线的状态颜色。 */
#pragma once
#include <QtWidgets>
#include <cmath>

// 选择观测状态的颜色（输入：设备表状态；输出：未知灰、监听蓝、在线绿、降级黄或离线红）
inline QColor statusColor(const QString& state){
    if(state=="ONLINE") return QColor("#45dfbc");
    if(state=="DEGRADED") return QColor("#ffc25a");
    if(state=="OFFLINE") return QColor("#ff7986");
    if(state=="已连接") return QColor("#71aaff");
    return QColor("#96a7bf");
}

// 设备表是唯一状态来源，图形只在状态更新或窗口重绘时读取它。
class Topology : public QWidget {
public:
    // 订阅状态列变化（输入：监控台持有的设备模型；输出：无返回值）
    explicit Topology(QStandardItemModel& model):model_(model){
        setMinimumSize(440,350);
        connect(&model_,&QStandardItemModel::dataChanged,this,[this](const QModelIndex& index){
            if(index.column()==1) update();
        });
        connect(&model_,&QStandardItemModel::rowsInserted,this,[this]{update();});
    }
protected:
    // 按内接范围缩放三角形（输入：重绘事件；输出：无返回值，输出到当前窗口）
    void paintEvent(QPaintEvent*) override{
        if(model_.rowCount()!=4) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QColor("#263951"));
        p.setBrush(QColor("#101c2b"));
        p.drawRoundedRect(rect().adjusted(1,1,-1,-1),14,14);
        const double zoom=font().pixelSize()/14.;
        const double scale=qMin(zoom*qBound(1.,qMin(width()/900.,height()/600.),1.35),
                                qMin(width()/460.,height()/360.));
        const double w=158*scale,h=66*scale;
        // 等边三角形高为边长的 √3/2，重心到顶点占高的 2/3。
        const double altitude=qMin(height()-h-42.,(width()-w-48.)*std::sqrt(3.)/2);
        const double half=altitude/std::sqrt(3.);
        const double top=(height()-altitude)/2, mid=width()/2.;
        const QPointF points[]={{mid,top+altitude*2/3},{mid,top},{mid-half,top+altitude},{mid+half,top+altitude}};
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor("#344961"),1.5,Qt::DashLine));
        p.drawPolygon(points+1,3);
        auto font=p.font();
        font.setPixelSize(qRound(13*scale));
        font.setBold(true);
        p.setFont(font);
        for(int i=1;i<4;++i){
            auto state=model_.item(i,1)->text();
            auto color=statusColor(state);
            p.setPen(QPen(color,2.5,state=="未知"?Qt::DashLine:Qt::SolidLine));
            p.drawLine(points[0],points[i]);
            QRectF badge(0,0,64*scale,25*scale);
            badge.moveCenter((points[0]+points[i])/2);
            p.setBrush(QColor("#101c2b"));
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(badge,6,6);
            p.setPen(color);
            p.drawText(badge,Qt::AlignCenter,i==2?"UART":"TCP");
        }
        for(int i=0;i<4;++i){
            auto state=model_.item(i,1)->text();
            auto color=statusColor(state);
            QRectF card(0,0,w,h);
            card.moveCenter(points[i]);
            p.setBrush(i==0?QColor("#183766"):QColor("#17273b"));
            p.setPen(QPen(color,1.6));
            p.drawRoundedRect(card,12,12);
            font.setPixelSize(qRound(17*scale));p.setFont(font);
            p.setPen(QColor("#f1f6ff"));
            p.drawText(card.adjusted(0,0,0,-22*scale),Qt::AlignCenter,model_.item(i,0)->text());
            p.setPen(color);
            font.setPixelSize(qRound(12*scale));p.setFont(font);
            p.drawText(card.adjusted(0,23*scale,0,0),Qt::AlignCenter,"●  "+(state=="未知"?"未知":state));
        }
    }
private:
    QStandardItemModel& model_; // 借用监控台设备表，行序为网关、动力、车身、仪表
};
