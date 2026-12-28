// SPDX-License-Identifier: GPL-3.0-or-later
#include <rack.hpp>
#include <mutex>
#include "../core/receiver.hpp"
using namespace rack;

struct Carbon : Module {
    enum { LATENCY, HOLD, MODE, CAL=MODE+4, OFFSET=CAL+4, PARAMS=OFFSET+4 };
    enum { CV, GATE=4, POLY=8, POLYGATE, OUTPUTS };
    enum { LINK, LOSS, ACTIVE, LIGHTS=ACTIVE+4 };
    struct Port : midi::Input {
        carbon::Inbox inbox;
        void onMessage(const midi::Message& msg) override {
            inbox.receive(msg.bytes.data(), msg.bytes.size());
        }
        ~Port() override { setDeviceId(-1); }
    } port;
    carbon::Receiver receiver;
    float volts[4]{};
    unsigned drops=0;
    float warning=0;
    int64_t lastFrame=-1;
    // Only UI and patch serialization access these, never process().
    std::mutex selection;
    std::string driver, device="CARBON Port 3";
    bool reopen=true;

    Carbon() {
        config(PARAMS,0,OUTPUTS,LIGHTS);
        configParam(LATENCY,4,32,10,"Buffer"," ms")->snapEnabled=true;
        configSwitch(HOLD,0,1,0,"CV reconstruction",{"Linear","Hold"});
        for(int i=0;i<4;i++) {
            std::string jack(1,'A'+i);
            configSwitch(MODE+i,0,2,0,jack+" mapping",{"1 V/oct","1.2 V/oct","Raw bipolar"});
            configParam(CAL+i,-100,100,0,jack+" calibration")->snapEnabled=true;
            configParam(OFFSET+i,-450,450,0,jack+" offset"," codes")->snapEnabled=true;
            configOutput(CV+i,jack+" CV");
            configOutput(GATE+i,jack+" gate");
        }
        configOutput(POLY,"CV A–D");
        configOutput(POLYGATE,"Gate A–D");
    }
    json_t* dataToJson() override {
        std::lock_guard<std::mutex> lock(selection);
        return json_pack("{s:s,s:s}","driver",driver.c_str(),"device",device.c_str());
    }
    void select(std::string d,std::string name) {
        std::lock_guard<std::mutex> lock(selection);
        driver=d; device=name; reopen=true;
    }
    void dataFromJson(json_t* j) override {
        auto d=json_string_value(json_object_get(j,"driver"));
        auto n=json_string_value(json_object_get(j,"device"));
        if(d && n) select(d,n);
    }
    // Resolve by name, never by stale enumeration index after unplug.
    void poll() {
        std::lock_guard<std::mutex> lock(selection);
        if(!reopen && port.getDeviceId()>=0 && port.getDeviceName(port.getDeviceId())==device) return;
        if(reopen || port.getDeviceId()>=0) {
            port.setDeviceId(-1);
            port.inbox.invalidate();
            reopen=false;
        }
        if(device.empty()) return;
        for(int id:midi::getDriverIds()) {
            auto d=midi::getDriver(id);
            if(!driver.empty() && driver!=d->getName()) continue;
            try {
                for(int index:d->getInputDeviceIds()) {
                    if(d->getInputDeviceName(index)!=device) continue;
                    port.setDriverId(id);
                    port.setDeviceId(index);
                    return;
                }
            } catch(const Exception&) { /* retry next poll */ }
        }
    }
    void process(const ProcessArgs& args) override {
        if(lastFrame>=0 && args.frame!=lastFrame+1) port.inbox.invalidate();
        lastFrame=args.frame;
        receiver.setLatency(unsigned(params[LATENCY].getValue()+.5f));
        receiver.hold=params[HOLD].getValue()>.5f;
        const auto& s=receiver.stats;
        auto before=s.gaps+s.restarts+s.overruns+s.underruns+s.timeouts;
        port.inbox.drain(receiver);
        auto& out=receiver.tick(args.sampleRate);
        auto lost=port.inbox.dropped.load();
        if(lost!=drops || before!=s.gaps+s.restarts+s.overruns+s.underruns+s.timeouts) warning=.5f;
        drops=lost;
        lights[LINK].setBrightness(out.playing);
        lights[LOSS].setBrightness(warning>0);
        if(warning>0) warning-=args.sampleTime;
        outputs[POLY].setChannels(4);
        outputs[POLYGATE].setChannels(4);
        for(int i=0;i<4;i++) {
            if(out.playing) {
                carbon::Mapping m;
                int mode=int(params[MODE+i].getValue()+.5f);
                m.mode=mode==2?carbon::Mapping::Raw:mode==1?carbon::Mapping::Pitch120:carbon::Mapping::Pitch;
                m.calibration=std::lround(params[CAL+i].getValue());
                m.offset=std::lround(params[OFFSET+i].getValue());
                volts[i]=m.volts(out.code[i]);
            }
            bool high=out.gates & (1u<<i);
            lights[ACTIVE+i].setSmoothBrightness(high,args.sampleTime);
            outputs[CV+i].setVoltage(volts[i]);
            outputs[POLY].setVoltage(volts[i],i);
            outputs[GATE+i].setVoltage(high?10:0);
            outputs[POLYGATE].setVoltage(high?10:0,i);
        }
    }
};

struct CarbonWidget : ModuleWidget {
    double nextPoll=0;
    CarbonWidget(Carbon* m) {
        setModule(m);
        box.size=Vec(150,RACK_GRID_HEIGHT);
        for(float x:{0.f,135.f}) for(float y:{0.f,365.f}) addChild(createWidget<ScrewSilver>(Vec(x,y)));
        addChild(createLightCentered<MediumLight<GreenLight>>(Vec(22,74),m,Carbon::LINK));
        addChild(createLightCentered<MediumLight<RedLight>>(Vec(88,74),m,Carbon::LOSS));
        for(int i=0;i<4;i++) {
            float x=24+34*i;
            addChild(createLightCentered<MediumLight<GreenLight>>(Vec(x,122),m,Carbon::ACTIVE+i));
            addOutput(createOutputCentered<PJ301MPort>(Vec(x,170),m,Carbon::CV+i));
            addOutput(createOutputCentered<PJ301MPort>(Vec(x,232),m,Carbon::GATE+i));
        }
        addOutput(createOutputCentered<PJ301MPort>(Vec(45,313),m,Carbon::POLY));
        addOutput(createOutputCentered<PJ301MPort>(Vec(105,313),m,Carbon::POLYGATE));
    }
    void step() override {
        auto m=getModule<Carbon>();
        double now=system::getTime();
        if(m && now>=nextPoll) { m->poll(); nextPoll=now+1; }
        ModuleWidget::step();
    }
    void draw(const DrawArgs& args) override {
        auto v=args.vg;
        nvgBeginPath(v); nvgRect(v,0,0,150,380); nvgFillColor(v,nvgRGB(23,32,40)); nvgFill(v);
        nvgBeginPath(v); nvgRoundedRect(v,9,257,132,93,8); nvgFillColor(v,nvgRGB(42,57,68)); nvgFill(v);
        nvgFontFaceId(v,APP->window->uiFont->handle);
        nvgTextAlign(v,NVG_ALIGN_CENTER|NVG_ALIGN_MIDDLE);
        auto text=[&](float x,float y,float size,const char* label) {
            nvgFontSize(v,size); nvgText(v,x,y,label,nullptr);
        };
        nvgFillColor(v,nvgRGB(255,170,71));
        text(75,28,24,"CARBON"); text(75,49,14,"USB CV"); text(75,273,13,"POLYPHONIC");
        nvgFillColor(v,nvgRGB(228,236,241));
        text(48,74,11,"LINK"); text(115,74,11,"LOSS");
        for(int i=0;i<4;i++) text(24+34*i,104,14,std::string(1,'A'+i).c_str());
        text(75,145,13,"CV"); text(75,207,13,"GATE");
        text(45,338,12,"CV"); text(105,338,12,"GATE"); text(75,365,10,"MIDI  /  PORT 3");
        ModuleWidget::draw(args);
    }
    void appendContextMenu(ui::Menu* menu) override {
        auto m=getModule<Carbon>();
        if(!m) return;
        menu->addChild(createSubmenuItem("MIDI input","",[m](ui::Menu* sub){
            auto add=[&](std::string label,std::string driver,std::string name){
                sub->addChild(createCheckMenuItem(label,"",[=]{
                    std::lock_guard<std::mutex> lock(m->selection);
                    return m->driver==driver && m->device==name;
                },[=]{ m->select(driver,name); m->poll(); }));
            };
            add("Off","",""); add("Auto: CARBON Port 3","","CARBON Port 3");
            for(int id:midi::getDriverIds()) {
                auto d=midi::getDriver(id);
                try {
                    for(int index:d->getInputDeviceIds()) {
                        auto name=d->getInputDeviceName(index);
                        add(d->getName()+": "+name,d->getName(),name);
                    }
                } catch(const Exception&) {}
            }
        }));
        auto slider=[m](ui::Menu* sub,int id){
            auto w=new ui::Slider;
            w->quantity=m->getParamQuantity(id); w->box.size.x=230; sub->addChild(w);
        };
        auto choice=[m](ui::Menu* sub,int id,int value,std::string label){
            auto q=m->getParamQuantity(id);
            sub->addChild(createCheckMenuItem(label,"",[=]{return std::lround(q->getValue())==value;},[=]{q->setValue(value);}));
        };
        slider(menu,Carbon::LATENCY);
        choice(menu,Carbon::HOLD,0,"Linear interpolation"); choice(menu,Carbon::HOLD,1,"Sample and hold");
        for(int i=0;i<4;i++) menu->addChild(createSubmenuItem(std::string("Jack ")+char('A'+i),"",[=](ui::Menu* sub){
            choice(sub,Carbon::MODE+i,0,"Pitch: 1 V/oct");
            choice(sub,Carbon::MODE+i,1,"Pitch: 1.2 V/oct");
            choice(sub,Carbon::MODE+i,2,"Raw bipolar");
            slider(sub,Carbon::CAL+i); slider(sub,Carbon::OFFSET+i);
        }));
    }
};

void init(Plugin* plugin) {
    plugin->addModel(createModel<Carbon,CarbonWidget>("CarbonUSB"));
}
