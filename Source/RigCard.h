#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

// Original scalable equipment drawings, shared by the signal path and the model browser.
struct RigCard final : juce::Button
{
    enum Kind { Gate, Drive, Amp, Cabinet, Equalizer, Reverb, Limiter };
    static constexpr int lightWidth=24;
    struct PowerLight final : juce::Button
    {
        PowerLight() : Button("Power")
        {
            setMouseCursor(juce::MouseCursor::PointingHandCursor);
            setBounds(0,1,lightWidth,26);
        }
        void paintButton(juce::Graphics& g,bool over,bool down) override
        {
            const auto hot=juce::Colour(0xffff8828);
            const auto lit=getToggleState();
            const bool focus=over || hasKeyboardFocus(false);
            if(lit || focus)
            {
                g.setColour(hot.withAlpha(focus?.24f:.09f));
                g.fillEllipse(4,5,16,16);
            }
            if(focus)
            {
                g.setColour(hot);
                g.drawEllipse(4.5f,5.5f,15,15,1.f);
            }
            g.setColour(down?juce::Colours::white:lit?hot:juce::Colour(0xff82828b));
            g.fillEllipse(8,9,8,8);
        }
    };
    PowerLight power;
    RigCard() : Button("Gear") {}
    int kind=0, variant=0;
    bool selected=false, enabledLight=true, imported=false;
    juce::String title, model, note;

    void configure(int type, juce::String heading, juce::String name, juce::String detail,
                   bool active, bool lit, int index, bool personal=false)
    {
        if (kind==type && title==heading && model==name && note==detail && selected==active
            && enabledLight==lit && index==variant && imported==personal) return;
        imported=personal;
        kind=type; title=heading; model=name; note=detail; selected=active; enabledLight=lit; variant=index;
        if (heading.isNotEmpty())
        {
            const auto action=juce::String(lit?"Bypass ":"Enable ")+heading;
            power.setName(action);
            power.setTooltip(action);
            power.setToggleState(lit,juce::dontSendNotification);
        }
        setName((imported?juce::String("Yours"):heading)+" "+name);
        setTooltip(name+"  "+detail);
        repaint();
    }

    juce::Rectangle<int> headingBounds() const
    {
        return {lightWidth,5,juce::jmax(0,getWidth()-2*lightWidth),18};
    }

    void paintButton(juce::Graphics& g, bool hover, bool down) override
    {
        using C=juce::Colour;
        auto r=getLocalBounds().toFloat().reduced(1);
        auto hot=C(0xffff8828);
        g.setGradientFill(juce::ColourGradient(C(selected?0xff452b17:0xff25262c),0,0,
                           C(down?0xff332013:0xff0d0e11),0,r.getHeight(),false));
        g.fillRoundedRectangle(r,6);
        if(hover) { g.setColour(hot.withAlpha(.09f)); g.fillRoundedRectangle(r,6); }
        g.setColour(selected||hover?hot:C(0xff393b42));
        g.drawRoundedRectangle(r,6,selected?1.8f:1.f);
        g.setFont(juce::FontOptions(11.f,juce::Font::bold));
        if (title.isNotEmpty())
        {
            g.setColour(selected?hot:C(0xffd4d7df));
            g.drawFittedText(title,headingBounds(),juce::Justification::centred,1,.75f);
        }
        if (imported)
        {
            // Keep the tag outside the centred illustration and the folder caption.
            const juce::Rectangle<int> badge(7,7,40,16);
            const auto cyan=C(0xff50d5ff);
            g.setColour(C(0xff123541));
            g.fillRoundedRectangle(badge.toFloat(),4.f);
            g.setColour(cyan.withAlpha(.55f));
            g.drawRoundedRectangle(badge.toFloat().reduced(.5f),4.f,1.f);
            g.setColour(cyan);
            g.setFont(juce::FontOptions(10.5f,juce::Font::bold));
            g.drawText("Yours",badge,juce::Justification::centred);
        }
        g.setColour(C(0xfff3f4f7));
        g.setFont(juce::FontOptions(12.5f,juce::Font::bold));
        g.drawFittedText(model,4,getHeight()-41,getWidth()-8,23,juce::Justification::centred,2,.8f);
        g.setFont(juce::FontOptions(11.5f));
        g.setColour(note.contains("trained")?C(0xff50d5ff):C(0xffb6bbc5));
        g.drawFittedText(note,3,getHeight()-18,getWidth()-6,15,juce::Justification::centred,1,.72f);
        auto zone=r.reduced(6,0).withTrimmedTop(title.isEmpty()?4.f:24.f).withTrimmedBottom(42);
        float scale=std::min(zone.getWidth()/(kind==Amp?113.f:kind==Equalizer?90.f:74.f),zone.getHeight()/66);
        g.addTransform(juce::AffineTransform::scale(scale).translated(zone.getCentreX()-56*scale,zone.getCentreY()-33*scale));
        auto box=[&](float x,float y,float w,float h,juce::uint32 c,float rad=2){
            g.setColour(C(c)); g.fillRoundedRectangle(x,y,w,h,rad);
        };
        auto dot=[&](float x,float y,float radius,juce::uint32 c){
            g.setColour(C(c)); g.fillEllipse(x-radius,y-radius,2*radius,2*radius);
        };
        auto word=[&](const juce::String& s,int y){
            g.setFont(juce::FontOptions(7.f,juce::Font::bold));g.setColour(C(0xfff7f3e8));
            g.drawFittedText(s,34,y,44,10,juce::Justification::centred,1);
        };
        auto dial=[&](float x,float y){
            dot(x,y,5,0xff5c5f65);dot(x,y,4,0xff0a0b0d);dot(x-1,y-2.5f,.8f,0xfff2f1ee);
        };
        if (kind==Amp)
        {
            const bool combo=model.startsWith("Fender")||model.startsWith("Vox")||model.startsWith("Magnatone");
            const bool gold=model.startsWith("Marshall")||model.startsWith("Friedman")||model.startsWith("Ceriatone");
            const bool mesh=model.startsWith("Peavey")||model.startsWith("ENGL")||model.startsWith("EVH");
            const bool violet=model.contains("Purple");
            const bool orange=model.startsWith("Orange");
            constexpr juce::uint32 face[]{0xffbc914a,0xff939ca0,0xff5c5d62,0xff8c4229,0xff8c7c65,0xff564964};
            box(36,3,40,9,0xff515056);box(39,5,34,6,0xff09090a);
            box(4,9,104,54,orange?0xffcc5714:0xff040405,6);
            box(8,12,96,47,combo?0xff625b50:violet?0xff33223c:0xff19191c);
            if(mesh)
                for(int j=0;j<6;++j)for(int i=0;i<22;++i)
                    dot(13+4.f*i+2*(j%2),16+4.f*j,1.35f,0xff65656b);
            else if(!gold)
                for(int i=0;i<23;++i)box(11+4.f*i,14,1.4f,43,combo?0xffb2a896:violet?0xff72517d:0xff3d3e44);
            else
                for(int i=0;i<10;++i)box(10,15+i*2.5f,92,.65f,0xff393639);
            float y=combo?14.f:41.f;
            box(9,y,94,15,gold?0xffc79c53:orange?0xfff9dfb3:face[unsigned(model.hashCode())%6]);
            for(int i=0;i<7;++i) dial(17+i*11.f,y+7);
            dot(96,y+7,2.4f,0xffff7124);
            box(33,combo?36.f:21.f,46,11,0xff0c0c0e);
            word(model.upToFirstOccurrenceOf(" ",false,false).toUpperCase(),combo?36:21);
        }
        else if (kind==Cabinet)
        {
            box(25,2,62,62,0xff040405,4);box(29,6,54,54,unsigned(model.hashCode())%2?0xff726350:0xff5b5953);
            int count=model.contains("1x")?1:model.contains("2x")?2:4;
            for(int i=0;i<count;++i){
                float x=count==1?56.f:43.f+26*(i%2), y=count<4?33.f:20.f+26*(i/2);
                dot(x,y,count==1?23.f:12.f,0xff1f2023);dot(x,y,6,0xff343334);
            }
            for(int i=0;i<27;++i){
                box(30+2.f*i,6,.7f,54,0x77bcb39e);box(29,7+2.f*i,54,.7f,0x77bcb39e);
            }
            box(46,29,20,7,0xff0d0d0f);
        }
        else if (kind==Equalizer)
        {
            box(13,10,86,46,0xff060709);box(16,13,80,40,0xff333740);
            for(int i=0;i<6;++i){
                box(24+i*12.f,17,3,31,0xff070709);
                box(21+i*12.f,30+float(variant==1?0:8*std::sin(i+variant)),9,5,0xffff922b);
            }
        }
        else
        {
            constexpr juce::uint32 colours[]{0xff56575b,0xffd68838,0xff369a53,0xffb34134,0xff4677ae};
            auto colour=kind==Gate?0xff377896:kind==Reverb?0xff80579b:kind==Limiter?0xffb44945:colours[variant%5];
            box(30,30,52,8,0xff93969a);box(34,3,44,62,0xff060709,5);box(35,1,42,60,colour,4);
            box(37,4,38,15,0xff16171b);
            for(int i=0;i<3;++i)dial(44+12.f*i,11);
            dot(56,23,2,enabledLight?0xffffbf65:0xff372921);
            word(kind==Gate?"GATE":kind==Limiter?"LIMIT":model.upToFirstOccurrenceOf(" ",false,false).toUpperCase(),25);
            box(39,36,34,20,0xff17191c);
            for(int i=0;i<5;++i)box(42,39+3.f*i,28,1,0xff4b4d52);
        }
    }
};
